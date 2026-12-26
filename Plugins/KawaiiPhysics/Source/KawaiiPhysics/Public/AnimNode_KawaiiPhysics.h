// Copyright 2019-2026 pafuhana1213. All Rights Reserved.

#pragma once

#include "Misc/EngineVersionComparison.h"
#include "BoneContainer.h"
#include "BonePose.h"
#include "Containers/Set.h"
#include "GameplayTagContainer.h"
#include "BoneControllers/AnimNode_AnimDynamics.h"
#include "BoneControllers/AnimNode_SkeletalControlBase.h"
#include "CollisionQueryParams.h"
#include "Engine/HitResult.h"
#include "HAL/CriticalSection.h"
#include "Templates/SharedPointer.h"
#include "ProfilingDebugging/CsvProfilerConfig.h"

// CSV プロファイラの量の stat を数えるか。UE 5.4 以前には CSV_PROFILER_STATS が無いので CSV_PROFILER で代用する
#if defined(CSV_PROFILER_STATS)
#define KAWAIIPHYSICS_CSV_STATS CSV_PROFILER_STATS
#else
#define KAWAIIPHYSICS_CSV_STATS CSV_PROFILER
#endif

#if !UE_VERSION_OLDER_THAN(5, 5, 0)
#include "StructUtils/InstancedStruct.h"
#else
#include "InstancedStruct.h"  
#endif

#if !UE_VERSION_OLDER_THAN(5, 6, 0)
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/BodyInstance.h"
#endif

#include "KawaiiPhysicsSyncBone.h"
#include "KawaiiPhysicsCollisionLimits.h"
#include "KawaiiPhysicsSimpleWorldCollision.h"
#include "KawaiiPhysicsSharedCollisionSubsystem.h"
#include "KawaiiPhysicsTypes.h"
#include "KawaiiPhysicsBoneConstraintTypes.h"
#include "AnimNode_KawaiiPhysics.generated.h"

class UKawaiiPhysics_CustomExternalForce;
class UKawaiiPhysicsLimitsDataAsset;
class UKawaiiPhysicsBoneConstraintsDataAsset;
class UMirrorDataTable;
struct FKawaiiPhysicsMirrorTableCache;
struct FKawaiiPhysics_ExternalForce_ProceduralWind;

#if ENABLE_ANIM_DEBUG
extern KAWAIIPHYSICS_API TAutoConsoleVariable<bool> CVarAnimNodeKawaiiPhysicsEnable;
extern KAWAIIPHYSICS_API TAutoConsoleVariable<bool> CVarAnimNodeKawaiiPhysicsDebug;
extern KAWAIIPHYSICS_API TAutoConsoleVariable<bool> CVarAnimNodeKawaiiPhysicsDebugLengthRate;
extern KAWAIIPHYSICS_API TAutoConsoleVariable<float> CVarAnimNodeKawaiiPhysicsDebugDrawThickness;
#endif

extern KAWAIIPHYSICS_API TAutoConsoleVariable<bool> CVarAnimNodeKawaiiPhysicsUseBoneContainerRefSkeletonWhenInit;

// 一時外力の実体と寿命
struct FKawaiiPhysicsTransientExternalForce
{
	FInstancedStruct Force;
	float RemainingLifetime = 0.0f;
	int64 HandleId = 0;
	// 一時突風の時刻の継承元（ExternalForces の index と、照合専用のポインタ。読むのは照合が通ったときだけ）。
	// 元が消えた・無効になった（Publisher の風の無効を含む）・時計が戻った・配列が変わったら INDEX_NONE / nullptr に戻し、以後は自分の時計で進む
	// Source of the transient gust's clock (ExternalForces index plus a pointer used only for identity checks).
	int32 SourceForceIndex = INDEX_NONE;
	const FKawaiiPhysics_ExternalForce_ProceduralWind* SourceWind = nullptr;
	// 構築時の元の時刻。最初の評価で一時突風の時計をここから始め、最初のサンプルを τ=dt にする
	// Source clock at build time; the first evaluation starts the gust's clock from here so the first sample is at dt.
	float SourceTimeAtRequest = 0.0f;
	float SourceUnscaledTimeAtRequest = 0.0f;
	// 一度でも PreApply を通ったか。通るまでは寿命を減らさない / Whether PreApply has run once; lifetime is held until then.
	bool bGustEvaluated = false;
	// 中の突風が終わり、片付けまでの猶予を数え始めたか / Whether the post-gust cleanup margin has started.
	bool bGustCompletionStarted = false;
	// ProceduralWind の一時突風か（汎用の一時外力と寿命の扱いが違う） / Whether this is a transient gust (lifetime handled differently from generic forces).
	bool bIsTransientGust = false;
};

// 一時突風の構築リクエスト
struct FKawaiiPhysicsTransientGustRequest
{
	float Strength = 0.0f;
	float RiseTime = 0.0f;
	float DecayTime = 0.0f;
	float HoldTime = 0.0f;
	FVector Direction = FVector::ZeroVector;
	int32 InheritForceIndex = INDEX_NONE;
	int64 HandleId = 0;
	bool bRealTimeEnvelope = false;
};

// 一時外力の停止リクエスト
struct FKawaiiPhysicsTransientForceStopRequest
{
	int64 HandleId = 0;
	float BlendOutTime = 0.0f;
};

// 物理設定の一時倍率の構築リクエスト
struct FKawaiiPhysicsSettingsMultiplierRequest
{
	FKawaiiPhysicsSettingsMultiplier Scale;
	float RiseTime = 0.0f;
	float HoldTime = 0.0f;
	float DecayTime = 0.0f;
	int64 HandleId = 0;
	bool bInfiniteHold = false; // ピークで Stop まで保持（Duration < 0） / Hold at peak until Stop (Duration < 0)
};

// 外部駆動の物理設定倍率の Push リクエスト
struct FKawaiiPhysicsSettingsMultiplierPushRequest
{
	FKawaiiPhysicsSettingsMultiplier Scale;
	float Alpha = 1.0f;                   // 0..1 クランプ済み
	int64 HandleId = 0;                   // 0 は無効
	int32 LeaseEvaluations = 0;           // 0=無期限。N回の評価でSetを受けなければ自動フェード
	float LeaseExpireBlendOutTime = 0.2f; // リース失効時のフェード秒
};

// 実行中の物理設定の一時倍率
struct FKawaiiPhysicsActiveSettingsMultiplier
{
	FKawaiiPhysicsSettingsMultiplier Scale;
	float RiseTime = 0.0f;
	float HoldTime = 0.0f;
	float DecayTime = 0.0f;
	float ElapsedTime = 0.0f;
	// 停止時にそれまでの適用率を退避し、そこを起点にフェードアウトさせるための係数
	float PeakAlpha = 1.0f;
	int64 HandleId = 0;
	bool bInfiniteHold = false; // ピークで Stop まで保持（Duration < 0） / Hold at peak until Stop (Duration < 0)
	bool bExternallyDriven = false; // 外部駆動項目。内部時間では消えず Stop/リース失効でのみフェード/除去
	float DrivenAlpha = 0.0f;       // 外部駆動時の適用率（0..1）
	int32 LeaseEvaluations = 0;     // 0=無期限
	int32 LeaseRemaining = 0;       // Set のたびに LeaseEvaluations へリセット、評価ごとに減算
	float LeaseExpireBlendOutTime = 0.2f;
};

// 任意スレッドからの一時外力キュー
struct FKawaiiPhysicsTransientForceQueue
{
	FCriticalSection Mutex;
	TArray<FKawaiiPhysicsTransientExternalForce> PendingForces;
	TArray<FKawaiiPhysicsTransientGustRequest> PendingGusts;
	TArray<FKawaiiPhysicsTransientForceStopRequest> PendingStops;
	TArray<FKawaiiPhysicsSettingsMultiplierRequest> PendingSettingsMultipliers;
	TArray<FKawaiiPhysicsSettingsMultiplierPushRequest> PendingSettingsMultiplierPushes;
	TArray<FKawaiiPhysicsTransientForceStopRequest> PendingSettingsMultiplierStops;
};

// worker専用ストアと共有キュー
struct FKawaiiPhysicsTransientForceStore
{
	TArray<FKawaiiPhysicsTransientExternalForce> Items;
	TArray<FKawaiiPhysicsActiveSettingsMultiplier> SettingsMultiplierItems;
	// Worker-owned consume buffers exchange capacity with the producer under Queue->Mutex.
	// Contents are reset after each consume; copied nodes start with independent empty buffers.
	TArray<FKawaiiPhysicsTransientExternalForce> ConsumingForces;
	TArray<FKawaiiPhysicsTransientGustRequest> ConsumingGusts;
	TArray<FKawaiiPhysicsTransientForceStopRequest> ConsumingStops;
	TArray<FKawaiiPhysicsSettingsMultiplierRequest> ConsumingSettingsMultipliers;
	TArray<FKawaiiPhysicsSettingsMultiplierPushRequest> ConsumingSettingsMultiplierPushes;
	TArray<FKawaiiPhysicsTransientForceStopRequest> ConsumingSettingsMultiplierStops;
	TSharedPtr<FKawaiiPhysicsTransientForceQueue, ESPMode::ThreadSafe> Queue =
		MakeShared<FKawaiiPhysicsTransientForceQueue, ESPMode::ThreadSafe>();

	FKawaiiPhysicsTransientForceStore() = default;
	// コピー先は独立した空ストアにして二重消費を避ける
	FKawaiiPhysicsTransientForceStore(const FKawaiiPhysicsTransientForceStore&) : FKawaiiPhysicsTransientForceStore() {}
	FKawaiiPhysicsTransientForceStore& operator=(const FKawaiiPhysicsTransientForceStore&) { return *this; }
};

/**
 * Simple World Collision の収集元 / Source for Simple World Collision
 */
UENUM(BlueprintType)
enum class EKawaiiPhysicsSimpleWorldCollisionSource : uint8
{
	/** このノード自身が収集する（従来どおり） / This node gathers on its own (legacy behavior). */
	Local UMETA(DisplayName = "Local"),
	/** 同じ Actor ファミリーの Kawaii Physics Shared Publisher（同じ Shared Tag）が収集した結果を読む。Publisher が無い間は押し出し無し / Reads what the Shared Publisher with the same Shared Tag in this actor family gathered. No push-out while no publisher exists. */
	Shared UMETA(DisplayName = "Shared"),
	/** Publisher があれば Shared、無ければ Local として動く。Publisher の出現・消失に追従する / Shared while a publisher exists, otherwise Local. Follows the publisher appearing or disappearing. */
	Auto UMETA(DisplayName = "Auto"),
};

/**
 * WindDirectionalSource の風を取得する位置 / Where to get the wind of WindDirectionalSource
 */
UENUM(BlueprintType)
enum class EKawaiiPhysicsWindSampleMode : uint8
{
	/** ノードのボーン群の中心で1回だけ取得し、全ボーンで使う / Gets the wind once at the center of the node's bones and uses it for all bones. */
	NodeCenter UMETA(DisplayName = "Node Center"),
	/** ボーンごとに取得する。点風源がボーンの近くにある場合に正確だが、ゲームスレッドの負荷が増える / Gets the wind for each bone. Accurate for a point wind source near the bones, but costs more game thread time. */
	PerBone UMETA(DisplayName = "Per Bone"),
};

USTRUCT(BlueprintType)
struct KAWAIIPHYSICS_API FAnimNode_KawaiiPhysics : public FAnimNode_SkeletalControlBase
{
	GENERATED_USTRUCT_BODY()

	/** 
	* 指定ボーンとそれ以下のボーンを制御対象に
	* Control the specified bone and the bones below it
	*/
	UPROPERTY(EditAnywhere, Category = "Bones")
	FBoneReference RootBone;

	/** 
	* 指定したボーンとそれ以下のボーンを制御対象から除去
	* Do NOT control the specified bone and the bones below it
	*/
	UPROPERTY(EditAnywhere, Category = "Bones")
	TArray<FBoneReference> ExcludeBones;

	/** 
	* 指定ボーンとそれ以下のボーンを制御対象に(追加用)
	* Control the specified bone and the bones below it (For Addition)
	*/
	UPROPERTY(EditAnywhere, Category = "Bones", meta=(TitleProperty="RootBone"))
	TArray<FKawaiiPhysicsRootBoneSetting> AdditionalRootBones;

	/** 
	* 0より大きい場合は、制御ボーンの末端にダミーボーンを追加。ダミーボーンを追加することで、末端のボーンの物理制御を改善
	* Add a dummy bone to the end bone if it's above 0. It affects end bone rotation. 
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Bones", meta = (PinHiddenByDefault, ClampMin = "0", Units = "cm"))
	float DummyBoneLength = 0.0f;

	/**
	* 隣接するボーン間に挿入するダミーボーンの最小分割数。コリジョン検出の精度を向上させる（例: スカートの足貫通防止）。0で無効。
	* bBoneSubdivisionDensifyByRadius が有効なときは、これを最小として半径に応じ追加配置される。
	* Minimum number of DummyBone subdivisions to insert between adjacent physics bones.
	* Improves collision detection (e.g., prevents skirts from penetrating legs). Set to 0 to disable.
	* When bBoneSubdivisionDensifyByRadius is enabled, this acts as a floor and more are added based on radius.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Bones > Bone Subdivision", meta = (PinHiddenByDefault, ClampMin = "0", ClampMax = "10"))
	int32 BoneSubdivisionCount = 0;

	/**
	* ボーン間ダミーボーンの速度積分（重力・風など）をスキップし、実ボーン間の補間位置からコリジョン・制約に参加（配置数には影響しない）。
	* When true, inter-bone dummy bones skip velocity integration (gravity/wind/etc.) and participate in collision and constraints from interpolated positions. Does not affect the number of dummies.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Bones > Bone Subdivision",
		meta = (PinHiddenByDefault, EditCondition = "BoneSubdivisionCount > 0"))
	bool bBoneSubdivisionCollisionOnly = true;

	/**
	* 半径に応じてダミーを追加配置し、コリジョン球でボーン間を概ね隙間なく被覆する。BoneSubdivisionCount を最小として、
	* ボーン間が半径に対して離れている区間ほど多く配置する（近接区間は最小のまま。1区間あたり最大50本）。
	* 有効中に Radius / RadiusCurve を変更した場合、ダミー数の再計算には再初期化（ABP再コンパイル等）が必要なことがある。
	* Add dummies based on radius so collision spheres roughly cover the gap between bones. Uses BoneSubdivisionCount as the
	* minimum and places more where bones are far apart relative to their radius (close segments keep the minimum; up to 50 per segment).
	* While enabled, changing Radius / RadiusCurve may need a re-init (e.g. recompiling the ABP) for the dummy count to update.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Bones > Bone Subdivision",
		meta = (PinHiddenByDefault, EditCondition = "BoneSubdivisionCount > 0"))
	bool bBoneSubdivisionDensifyByRadius = false;

	/**
	* 横方向BoneConstraintに沿って挿入するコリジョン代理ダミーの分割数。隣接チェーン（列）間の隙間をコリジョン点で埋めて貫通を防ぐ。
	* Number of collision-proxy dummies to insert along each horizontal BoneConstraint. Fills horizontal gaps between adjacent chains (columns) to prevent penetration.
	* BoneSubdivisionCountと組み合わせると布面に2Dグリッド状のコリジョン点が並ぶ。0で無効。端点コリジョンが既に重なる接続(間隔<=2*半径)には挿入しない。BoneSubdivisionCountとは独立。
	* Combine with BoneSubdivisionCount for a 2D grid of collision points. 0 to disable. Skipped where the endpoint collisions already overlap (spacing <= 2*radius). Independent of BoneSubdivisionCount.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Bones > Bone Subdivision",
		meta = (PinHiddenByDefault, ClampMin = "0", ClampMax = "10"))
	int32 BoneConstraintSubdivisionCount = 0;

	/**
	* bridge dummyが受けたコリジョン変位を端点ボーンへ転送する強さ。0=転送なし、1=端点との距離比に応じた標準的な押し出し。
	* これにより列の間で動くコライダーが実ボーンを押し出せる（貫通防止フィードバックの本体）。剛性が強すぎる場合は下げる。
	* Strength of transferring a bridge dummy's collision displacement to its endpoint bones (0 = none, 1 = standard
	* push weighted by proximity). This is what lets a collider moving between columns actually push the real bones.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Bones > Bone Subdivision",
		meta = (PinHiddenByDefault, ClampMin = "0.0", ClampMax = "2.0", UIMin = "0.0", UIMax = "2.0", EditCondition = "BoneConstraintSubdivisionCount > 0"))
	float BoneConstraintSubdivisionFeedbackScale = 1.0f;

	/**
	* ボーンの前方。物理制御やダミーボーンの配置位置に影響
	* Bone forward direction. Affects the placement of physical controls and dummy bones
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Bones", meta = (PinHiddenByDefault))
	EBoneForwardAxis BoneForwardAxis = EBoneForwardAxis::X_Positive;

	/** 
	* 物理制御の基本設定
	* Basic physics settings
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics Settings",
		meta = (PinHiddenByDefault, DisplayPriority=0))
	FKawaiiPhysicsSettings PhysicsSettings;

	/**
	* 物理制御を行う座標系（Component以外の場合は微小のパフォーマンス低下が発生しますが、急激なRootボーンの移動・回転の影響を回避することができます）
	* Simulation space for physics control (Using anything other than ComponentSpace may cause a slight performance drop, but it can avoid the impact of sudden Root bone movement and rotation)
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics Settings", meta = (PinHiddenByDefault))
	EKawaiiPhysicsSimulationSpace SimulationSpace = EKawaiiPhysicsSimulationSpace::ComponentSpace;

	/**
	* BaseBone座標系時の基準となるボーン
	* BaseBone coordinate system reference bone
	*/
	UPROPERTY(EditAnywhere, Category = "Physics Settings",
		meta = (PinHiddenByDefault, EditCondition= "SimulationSpace == EKawaiiPhysicsSimulationSpace::BaseBoneSpace",
			EditConditionHides))
	FBoneReference SimulationBaseBone;

	/** 
	* ターゲットとなるフレームレート
	* Target Frame Rate
	*/
	UPROPERTY(EditAnywhere, Category = "Physics Settings", meta = (ClampMin = "1", UIMin = "1"))
	int32 TargetFramerate = 60;

	// 範囲は GetEffectiveTimeScale と揃える。固定サブステップでは 1 フレームのステップ数が MaxSubsteps を超えた分の時間は捨てられる
	// Keep the range in sync with GetEffectiveTimeScale. With fixed substepping, time beyond MaxSubsteps steps per frame is dropped
	/**
	* 物理の時間の進む速さの倍率（0.5 で半分の速さ、2.0 で倍速）。ワールドや Actor の時間とは別に、このノードの物理だけを遅く・速くする
	* Multiplier for how fast physics time advances (0.5 = half speed, 2.0 = double speed). Slows down or speeds up only this node's physics, separately from world or actor time
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics Settings",
		meta = (PinHiddenByDefault, ClampMin = "0.01", ClampMax = "10", UIMin = "0.01", UIMax = "2"))
	float TimeScale = 1.0f;

	/** 
	* 物理の空回し回数。物理処理が落ち着いてから開始・表示したい際に使用
	* Number of times physics has been idle. Used when you want to start/display after physics processing has settled down
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics Settings",
		meta = (PinHiddenByDefault, EditCondition="bNeedWarmUp", ClampMin = "0"))
	int32 WarmUpFrames = 0;
	/** 
	* ResetDynamics時に物理の空回しを行うフラグ。bNeedWarmUp が OFF でも、WarmUpFrames が 1 以上なら空回しを行う
	* Flag to warm up physics on ResetDynamics. Runs when WarmUpFrames is 1 or more, even if bNeedWarmUp is off
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics Settings",
		meta = (PinHiddenByDefault, EditCondition="bNeedWarmUp"))
	bool bUseWarmUpWhenResetDynamics = true;

	/** 物理の空回し（ウォームアップ）を行うフラグ / Flag to warm up the physics simulation */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics Settings",
		meta = (PinHiddenByDefault, InlineEditConditionToggle))
	bool bNeedWarmUp = false;

	/** 
	* 1フレームにおけるSkeletalMeshComponentの移動量が設定値を超えた場合、その移動量を物理制御に反映しない
	* If the amount of movement of a SkeletalMeshComponent in one frame exceeds the set value, that amount of movement will not be reflected in the physics control.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics Settings", meta = (PinHiddenByDefault, Units = "cm"))
	float TeleportDistanceThreshold = 300.0f;

	/** 
	* 1フレームにおけるSkeletalMeshComponentの回転量が設定値を超えた場合、その回転量を物理制御に反映しない。回転量は短い側の角度（0～180度）なので、180以上では回転で判定しない
	* If the rotation amount of SkeletalMeshComponent in one frame exceeds the set value, the rotation amount will not be reflected in the physics control. The rotation is the shorter angle (0 to 180 degrees), so 180 or more disables the rotation check.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics Settings", meta = (PinHiddenByDefault, Units = "Degrees"))
	float TeleportRotationThreshold = 10.0f;

	/** 
	* 指定した軸に応じた平面上に各ボーンを固定
	* Fix the bone on the specified plane 
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics Settings", meta = (PinHiddenByDefault))
	EPlanarConstraint PlanarConstraint = EPlanarConstraint::None;

	/**
	* SkeletalMeshComponentの移動量を物理挙動に反映する際に適用されるスケール。
	* Scale to apply when reflecting the movement of the SkeletalMeshComponent in physical behavior.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics Settings",
		meta = (PinHiddenByDefault))
	FVector SkelCompMoveScale = FVector::One();

	/** 
 	* 各ボーンの物理パラメータを毎フレーム更新するフラグ。
 	* 無効にするとパフォーマンスが僅かに改善するが、実行中に物理パラメータを変更することが不可能に
	* Flag to update the physics parameters of each bone every frame.
	* Disabling this will slightly improve performance, but it will make it impossible to change physics parameters during execution.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics Settings", AdvancedDisplay,
		meta = (PinHiddenByDefault))
	bool bUpdatePhysicsSettingsInGame = true;

	/** 
	* 制御対象のボーンが見つからない場合にTransformをリセットするフラグ。基本的には無効を推奨
	* Flag to reset Transform when the controlled bone is not found. It is generally recommended to disable this.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics Settings", AdvancedDisplay,
		meta = (PinHiddenByDefault))
	bool ResetBoneTransformWhenBoneNotFound = false;

	/** 
	* 各ボーンに適用するPhysics Settings/ Damping パラメータを補正。
	* 「RootBoneから特定のボーンまでの長さ / RootBoneから末端のボーンまでの長さ」(0.0~1.0)の値におけるカーブの値を各パラメータに乗算
	* Corrects the Physics Settings/Damping parameters applied to each bone.
	* Multiplies each parameter by the curve value for "Length from RootBone to specific bone / Length from RootBone to end bone" (0.0~1.0).
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics Settings > Curves",
		meta = (PinHiddenByDefault, DisplayName = "Damping Rate by Bone Length Rate"))
	FRuntimeFloatCurve DampingCurveData;

	/** 
	* 各ボーンに適用するPhysics Settings/ Stiffness パラメータを補正。
	* 「RootBoneから特定のボーンまでの長さ / RootBoneから末端のボーンまでの長さ」(0.0~1.0)の値におけるカーブの値を各パラメータに乗算
	* Corrects the Physics Settings/Stiffness parameters applied to each bone.
	* Multiplies each parameter by the curve value for "Length from RootBone to specific bone / Length from RootBone to end bone" (0.0~1.0).
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics Settings > Curves",
		meta = (PinHiddenByDefault, DisplayName = "Stiffness Rate by Bone Length Rate"))
	FRuntimeFloatCurve StiffnessCurveData;

	/** 
	* 各ボーンに適用するPhysics Settings/ WorldDampingLocation パラメータを補正。
	* 「RootBoneから特定のボーンまでの長さ / RootBoneから末端のボーンまでの長さ」(0.0~1.0)の値におけるカーブの値を各パラメータに乗算
	* Corrects the Physics Settings/WorldDampingLocation parameters applied to each bone.
	* Multiplies each parameter by the curve value for "Length from RootBone to specific bone / Length from RootBone to end bone" (0.0~1.0).
	* ※基となる値の意味は WorldDampingLocation を参照（大きいほど移動量を抑制 = 反映率は 1 - 値）
	* Note: see WorldDampingLocation for the base value's meaning (higher = more suppression; reflection factor = 1 - value).
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics Settings > Curves",
		meta = (PinHiddenByDefault, DisplayName = "World Damping Location Rate by Bone Length Rate"))
	FRuntimeFloatCurve WorldDampingLocationCurveData;

	/** 
	* 各ボーンに適用するPhysics Settings/ WorldDampingRotation パラメータを補正。
	* 「RootBoneから特定のボーンまでの長さ / RootBoneから末端のボーンまでの長さ」(0.0~1.0)の値におけるカーブの値を各パラメータに乗算
	* Corrects the Physics Settings/WorldDampingRotation parameters applied to each bone.
	* Multiplies each parameter by the curve value for "Length from RootBone to specific bone / Length from RootBone to end bone" (0.0~1.0).
	* ※基となる値の意味は WorldDampingRotation を参照（大きいほど回転量を抑制 = 反映率は 1 - 値）
	* Note: see WorldDampingRotation for the base value's meaning (higher = more suppression; reflection factor = 1 - value).
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics Settings > Curves",
		meta = (PinHiddenByDefault, DisplayName = "World Damping Rotation Rate by Bone Length Rate"))
	FRuntimeFloatCurve WorldDampingRotationCurveData;

	/** 
	* 各ボーンに適用するPhysics Settings/ CollisionRadius パラメータを補正。
	* 「RootBoneから特定のボーンまでの長さ / RootBoneから末端のボーンまでの長さ」(0.0~1.0)の値におけるカーブの値を各パラメータに乗算
	* Corrects the Physics Settings/CollisionRadius parameters applied to each bone.
	* Multiplies each parameter by the curve value for "Length from RootBone to specific bone / Length from RootBone to end bone" (0.0~1.0).
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics Settings > Curves",
		meta = (PinHiddenByDefault, DisplayName = "Radius Rate by Bone Length Rate"))
	FRuntimeFloatCurve RadiusCurveData;

	/** 
	* 各ボーンに適用するPhysics Settings/ LimitAngle パラメータを補正。Per Axis モードでは全軸の Min/Max に乗算
	* 「RootBoneから特定のボーンまでの長さ / RootBoneから末端のボーンまでの長さ」(0.0~1.0)の値におけるカーブの値を各パラメータに乗算
	* Corrects the Physics Settings/LimitAngle parameters applied to each bone. In Per Axis mode it scales Min/Max of every axis.
	* Multiplies each parameter by the curve value for "Length from RootBone to specific bone / Length from RootBone to end bone" (0.0~1.0).
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics Settings > Curves",
		meta = (PinHiddenByDefault, DisplayName = "LimitAngle Rate by Bone Length Rate"))
	FRuntimeFloatCurve LimitAngleCurveData;

	/** 
	* コリジョン（球）
	* Spherical Collision
	*/
	UPROPERTY(EditAnywhere, Category = "Collision", meta = (DisplayName = "Spherical Collision"))
	TArray<FSphericalLimit> SphericalLimits;
	/** 
	* コリジョン（カプセル）
	* Capsule Collision
	*/
	UPROPERTY(EditAnywhere, Category = "Collision", meta = (DisplayName = "Capsule Collision"))
	TArray<FCapsuleLimit> CapsuleLimits;
	/**
	* コリジョン（テーパードカプセル）
	* Tapered Capsule Collision
	*/
	UPROPERTY(EditAnywhere, Category = "Collision", meta = (DisplayName = "Tapered Capsule Collision"))
	TArray<FTaperedCapsuleLimit> TaperedCapsuleLimits;
	/** 
	* コリジョン（ボックス）
	* Box Collision
	*/
	UPROPERTY(EditAnywhere, Category = "Collision", meta = (DisplayName = "Box Collision"))
	TArray<FBoxLimit> BoxLimits;
	/** 
	* コリジョン（平面）
	* Planar Collision
	*/
	UPROPERTY(EditAnywhere, Category = "Collision", meta = (DisplayName = "Planar Collision"))
	TArray<FPlanarLimit> PlanarLimits;

	/** 
	* コリジョン設定（DataAsset版）。別AnimNode・ABPで設定を流用したい場合はこちらを推奨
	* Collision settings (DataAsset version). This is recommended if you want to reuse the settings for another AnimNode or ABP.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision", meta = (PinHiddenByDefault, DisplayName = "Collision Data Asset"))
	TObjectPtr<UKawaiiPhysicsLimitsDataAsset> LimitsDataAsset = nullptr;

	/** 
	* コリジョン設定（PhysicsAsset版）。別AnimNode・ABPで設定を流用したい場合はこちらを推奨
	* このノードが揺らすボーンに付いたボディも取り込むため、揺れもの自身が押し出されることがある。その場合は、そのボディを除いた PhysicsAsset を使う
	* Collision settings (PhysicsAsset). This is recommended if you want to reuse the settings for another AnimNode or ABP.
	* Bodies on bones simulated by this node are also imported, which can push the simulated bones themselves. In that case, use a PhysicsAsset without those bodies.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision", meta = (PinHiddenByDefault, DisplayName = "Physics Asset for Collision"))
	TObjectPtr<UPhysicsAsset> PhysicsAssetForLimits = nullptr;

	/**
	* コリジョンのミラーリング設定。設定すると既存コリジョン（AnimNode直値 / DataAsset / PhysicsAsset）をMirrorDataTableで解決したミラー先ボーンへ自動複製（中央ボーンはスキップ）
	* Mirroring source for collisions. If set, existing collisions are automatically duplicated onto the mirrored bones resolved via the MirrorDataTable (center bones are skipped).
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision", meta = (PinHiddenByDefault, DisplayName = "Mirror Data Table for Collision"))
	TObjectPtr<UMirrorDataTable> MirrorDataTableForLimits = nullptr;

	/**
	* ONの場合、ミラー先ボーンに同形状タイプのコリジョン（Mirror由来を除く）が既にあればミラー生成をスキップ
	* If true, skip generating a mirrored collision when the mirrored bone already has a collision of the same shape type (excluding Mirror-sourced ones).
	*/
	UPROPERTY(EditAnywhere, Category = "Collision", meta = (PinHiddenByDefault))
	bool bSkipMirroredBoneWithExistingCollision = true;

	/**
	* コリジョン設定（DataAsset / PhysicsAsset / ミラー由来）における球コリジョンのプレビュー
	* Preview of sphere collision from the DataAsset, PhysicsAsset and mirroring
	*/
	UPROPERTY(Transient, VisibleAnywhere, AdvancedDisplay, Category = "Collision", meta = (DisplayName = "Spherical Collision Data"))
	TArray<FSphericalLimit> SphericalLimitsData;
	/** 
	* コリジョン設定（DataAsset / PhysicsAsset / ミラー由来）におけるカプセルコリジョンのプレビュー
	* Preview of capsule collision from the DataAsset, PhysicsAsset and mirroring
	*/
	UPROPERTY(Transient, VisibleAnywhere, AdvancedDisplay, Category = "Collision", meta = (DisplayName = "Capsule Collision Data"))
	TArray<FCapsuleLimit> CapsuleLimitsData;
	/**
	* コリジョン設定（DataAsset / PhysicsAsset / ミラー由来）におけるテーパードカプセルコリジョンのプレビュー
	* Preview of tapered capsule collision from the DataAsset, PhysicsAsset and mirroring
	*/
	UPROPERTY(Transient, VisibleAnywhere, AdvancedDisplay, Category = "Collision", meta = (DisplayName = "Tapered Capsule Collision Data"))
	TArray<FTaperedCapsuleLimit> TaperedCapsuleLimitsData;
	/** 
	* コリジョン設定（DataAsset / PhysicsAsset / ミラー由来）におけるボックスコリジョンのプレビュー
	* Preview of box collision from the DataAsset, PhysicsAsset and mirroring
	*/
	UPROPERTY(Transient, VisibleAnywhere, AdvancedDisplay, Category = "Collision", meta = (DisplayName = "Box Collision Data"))
	TArray<FBoxLimit> BoxLimitsData;
	/** 
	* コリジョン設定（DataAsset / ミラー由来）における平面コリジョンのプレビュー
	* Preview of planar collision from the DataAsset and mirroring
	*/
	UPROPERTY(Transient, VisibleAnywhere, AdvancedDisplay, Category = "Collision", meta = (DisplayName = "Planar Collision Data"))
	TArray<FPlanarLimit> PlanarLimitsData;

	/**
	 * コリジョンを同じActor/ChildActorファミリー内のKawaiiPhysicsに共有する
	 * Provide this node's collision limits to KawaiiPhysics nodes in the same attached actor family
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision > Shared Collision", meta = (PinHiddenByDefault))
	bool bSharedCollisionSource = false;

	/**
	 * 同じActor/ChildActorファミリー内のKawaiiPhysicsから共有コリジョンを使用する
	 * 同じAnimGraph内で同一フレームの結果を使うには、SourceノードをTargetノードより先に評価される位置へ配置してください。
	 * Use shared collision limits from source KawaiiPhysics nodes in the same attached actor family.
	 * To use same-frame data in one AnimGraph, place the source node so it evaluates before the target node.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision > Shared Collision",
		meta = (PinHiddenByDefault, EditCondition = "!bSharedCollisionSource"))
	bool bUseSharedCollision = false;

	/**
	 * 共有コリジョンのグループタグ（同じActor/ChildActorファミリー内のSource/Target両方で使用）
	 * Group tag for shared collision (used by both source and target in the same attached actor family)
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision > Shared Collision",
		meta = (PinHiddenByDefault, EditCondition = "bSharedCollisionSource || bUseSharedCollision"))
	FGameplayTag SharedCollisionGroupTag;

	/** 共有コリジョンの再初期化を要求 / Request shared collision reinitialization */
	void RequestSharedCollisionReinit() { bSharedCollisionNeedsReinit = true; }
	/** シンプルワールドコリジョンの再初期化を要求 / Request simple world collision reinitialization */
	void RequestSimpleWorldCollisionReinit();
	/** ボーン構造に依存する設定変更後の再初期化を要求 / Request modify-bone rebuild after topology-affecting settings change */
	void RequestModifyBonesReinit()
	{
		bModifyBonesNeedsReinit = true;
		// 作り直しに使う RootBone などのボーン参照も、新しい値で初期化し直す
		bBoneReferencesNeedReinit = true;
	}
	/**
	 * ボーン参照（RootBone、コリジョンの DrivingBone、SyncBones など）を次の評価で初期化し直すよう要求
	 * Request that bone references (RootBone, collision DrivingBones, SyncBones, ...) are re-initialized on the next evaluation
	 */
	void RequestBoneReferencesReinit() { bBoneReferencesNeedReinit = true; }
	/**
	 * データアセット由来のコリジョンと拘束（LimitsDataAsset / PhysicsAsset / Mirror / BoneConstraintsDataAsset）を
	 * 次の評価で作り直すよう要求
	 * Request that collisions and constraints from data assets (LimitsDataAsset / PhysicsAsset / Mirror /
	 * BoneConstraintsDataAsset) are rebuilt on the next evaluation
	 */
	void RequestLimitAssetsReapply()
	{
		bLimitAssetsNeedReapply = true;
		bBoneReferencesNeedReinit = true;
	}
	/**
	 * SyncBones の対象（子ボーン一覧・ModifyBone の番号など）を次の評価で作り直すよう要求。ModifyBones は作り直さない
	 * Request that the SyncBones targets (child target lists, ModifyBone indices, ...) are rebuilt on the next
	 * evaluation. ModifyBones are not rebuilt
	 */
	void RequestSyncBonesReinit()
	{
		bSyncBonesNeedReinit = true;
		bBoneReferencesNeedReinit = true;
	}
	/** 次の評価で各ボーンの物理設定を更新 / Refresh per-bone physics settings on the next evaluation */
	void RequestPhysicsSettingsRefresh() { bPhysicsSettingsRefreshRequested = true; }

	/**
	* Bone Constraintで用いる剛性タイプ
	* Stiffness type to use in Bone Constraint
	* http://blog.mmacklin.com/2016/10/12/xpbd-slides-and-stiffness/
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision > Bone Constraint",
		meta = (PinHiddenByDefault))
	EXPBDComplianceType BoneConstraintGlobalComplianceType = EXPBDComplianceType::Leather;
	/** 
	* Bone Constraintの処理回数（コリジョン処理前）
	* Number of Bone Constraints processed before collision processing
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision > Bone Constraint",
		meta = (PinHiddenByDefault))
	int32 BoneConstraintIterationCountBeforeCollision = 1;
	/** 
	* Bone Constraintの処理回数（コリジョン処理後）
	* Number of Bone Constraints processed after collision processing
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision > Bone Constraint",
		meta = (PinHiddenByDefault))
	int32 BoneConstraintIterationCountAfterCollision = 1;
	/** 
	* 末端ボーンをBoneConstraint処理の対象にした場合、自動的にダミーボーンも処理対象にするフラグ
	* Flag to automatically processes dummy bones when the end bones are subject to BoneConstraint processing.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision > Bone Constraint",
		meta = (PinHiddenByDefault))
	bool bAutoAddChildDummyBoneConstraint = true;

	/** 
	* BoneConstraint処理の対象となるボーンのペアを設定。スカートのように、ボーン間の距離を維持したい場合に使用
	* Sets the bone pair to be processed by BoneConstraint. Used when you want to maintain the distance between bones, such as a skirt.
	*/
	UPROPERTY(EditAnywhere, Category = "Collision > Bone Constraint", meta=(TitleProperty="{Bone1} - {Bone2}"))
	TArray<FModifyBoneConstraint> BoneConstraints;

	/** 
	* BoneConstraint処理の対象となるボーンのペアを設定 (DataAsset版）。別AnimNode・ABPで設定を流用したい場合はこちらを推奨
	* Set the bone pairs to be processed by BoneConstraint (DataAsset version). If you want to reuse the settings for another AnimNode or another ABP, this is recommended.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision > Bone Constraint",
		meta = (PinHiddenByDefault))
	TObjectPtr<UKawaiiPhysicsBoneConstraintsDataAsset> BoneConstraintsDataAsset;

	/** 
	* BoneConstraint処理の対象となるボーンのペアのプレビュー
	* Preview of bone pairs that will be processed by BoneConstraint
	*/
	UPROPERTY(Transient, VisibleAnywhere, Category = "Collision > Bone Constraint", AdvancedDisplay,
		meta=(TitleProperty="{Bone1} - {Bone2}"))
	TArray<FModifyBoneConstraint> BoneConstraintsData;
	// ランタイムキャッシュ(BoneConstraints + BoneConstraintsData)。InitBoneConstraints で再構築されるため非シリアライズ。
	// Runtime cache rebuilt in InitBoneConstraints; not serialized.
	UPROPERTY(Transient)
	TArray<FModifyBoneConstraint> MergedBoneConstraints;

	/**
	* 同期元のボーンの移動を物理制御下のボーンに適用します（回転は適用しません）。スカートが足などを貫通するのを防ぐのに役立ちます
	* Applies the movement of the sync source bone to the bone under physics control (rotation is not applied). Helps prevent skirts from penetrating legs, etc.
	*/
	UPROPERTY(EditAnywhere, Category = "Force > Sync Bone", meta=(TitleProperty="{Bone}"))
	TArray<FKawaiiPhysicsSyncBone> SyncBones;

	/**
	* 重力
	* Gravity
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Force",
		meta = (PinHiddenByDefault))
	FVector Gravity = FVector::ZeroVector;

	/**
	* 旧版（v1.19 以前）の重力の挙動に合わせるための互換設定。新規のセットアップでは false のまま使う
	* true : 従来互換（位置に 0.5 * Gravity * dt^2 を加算）
	* false: AnimDynamics互換（速度に Gravity * dt を加算してから位置更新）
	* Compatibility setting to match the gravity behavior of older versions (v1.19 and earlier). Leave false for new setups
	* true : Legacy compatibility (add 0.5 * Gravity * dt^2 to position)
	* false: AnimDynamics compatibility (add Gravity * dt to velocity before updating position)
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Force", AdvancedDisplay, meta = (PinHiddenByDefault))
	bool bUseLegacyGravity = false;

	/**
	* Gravityベクトルにプロジェクト設定の DefaultGravityZ（絶対値）を乗算する処理のフラグ
	* Flag to multiply the DefaultGravityZ (absolute value) of the project settings to the Gravity vector
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Force", meta = (PinHiddenByDefault))
	bool bUseDefaultGravityZProjectSetting = false;

	// 重力をワールド座標系で扱うかどうかのフラグ
	// Flag to handle gravity in world coordinate system
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Force", meta = (PinHiddenByDefault))
	bool bUseWorldSpaceGravity = true;

	// 外力としてWindDirectionalSourceの影響を受けるかどうかのフラグ
	// Flag to receive the influence of WindDirectionalSource as an external force
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Force", meta = (PinHiddenByDefault))
	bool bEnableWind = false;

	/** 
	* WindDirectionalSourceによる風の影響度。ClothやSpeedTreeとの併用目的
	* Influence of wind by WindDirectionalSource. For use with Cloth and SpeedTree
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Force",
		meta = (EditCondition = "bEnableWind", PinHiddenByDefault))
	float WindScale = 1.0f;

	/** 
    * WindDirectionalSourceによる風方向に与えるノイズ（角度）
    * Noise(Degree) of wind by WindDirectionalSource. For use with Cloth and SpeedTree
    */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Force",
		meta = (EditCondition = "bEnableWind", Units = "Degrees", ClampMin=0, PinHiddenByDefault))
	float WindDirectionNoiseAngle = 0.0f;

	/**
	* WindDirectionalSourceの風を取得する位置。Windと外力のWindで共通
	* Where to get the wind of WindDirectionalSource. Shared by Wind and the Wind external force
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Force", meta = (PinHiddenByDefault))
	EKawaiiPhysicsWindSampleMode WindSampleMode = EKawaiiPhysicsWindSampleMode::NodeCenter;

	/**
	* 単純な外力ベクトル。毎ステップ、位置に SimpleExternalForce * DeltaTime を加える。
	* Verlet のため、加えた変位は次のステップの速度にも残り、一定の向きに押し続ける力として働く
	* Simple external force vector. Adds SimpleExternalForce * DeltaTime to the position every step.
	* Because of Verlet integration, the offset carries into the next step's velocity, so it acts as a steady push in one direction
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Force > External Force",
		meta = (PinHiddenByDefault))
	FVector SimpleExternalForce = FVector::ZeroVector;

	// 単純な外力をワールド座標系で扱うかどうかのフラグ
	// Flag to handle simple external forces in world coordinate system
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Force > External Force",
		meta = (PinHiddenByDefault))
	bool bUseWorldSpaceSimpleExternalForce = true;
	
	/** 
	* 外力のプリセット。C++で独自のプリセットを追加可能(Instanced Struct)
	* External force presets. You can add your own presets in C++.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Force > External Force",
		meta = (BaseStruct = "/Script/KawaiiPhysics.KawaiiPhysics_ExternalForce", ExcludeBaseStruct))
	TArray<FInstancedStruct> ExternalForces;

	FKawaiiPhysicsTransientForceStore TransientForceStore;
#if !UE_BUILD_SHIPPING
	TSet<int64> WarnedInfiniteHoldSettingsMultiplierEvictionHandleIds;
	static constexpr int32 MaxWarnedInfiniteHoldSettingsMultiplierEvictionHandleIds = 64;
#endif
	static constexpr int32 MaxTransientExternalForces = 8;
	static constexpr int32 MaxPhysicsSettingsMultipliers = 8;
	// 半径チェックの持ち越し上限 / Cap on radius-check deferrals
	static constexpr uint8 MaxSimpleWorldRadiusCheckDeferrals = 3;
	// InheritForceIndex 用センチネル: 有効な authored ProceduralWind すべてに 1 つずつ transient 突風を展開する（展開はノードの一時外力上限 MaxTransientExternalForces の範囲内）
	// Sentinel for InheritForceIndex: spawn one transient gust per enabled authored ProceduralWind (expansion is bounded by MaxTransientExternalForces).
	static constexpr int32 TransientGustInheritAllWinds = -2;

	// 一時外力ハンドルIDを生成する。ID は同期データを運ばず payload はキュー Mutex 保護のため relaxed で十分。
	static int64 GenerateTransientHandleId();

	/**
	 * 実行時専用の一時外力をリクエストする。任意スレッド可で、Mutex 保護されたキューへ積む。
	 * BP再コンパイルやノード再初期化で失われる。外力の Initialize(Context) は、最初に使う前に評価中のワーカースレッドで呼ばれる。
	 * ストアはGC追跡外。UObject参照を含む外力を渡す場合は呼び出し側が参照の生存を保証すること / The store is not GC-tracked; callers passing forces with UObject references must keep those objects alive.
	 * Request a runtime-only transient external force. Callable from any thread; it is queued under a mutex.
	 * Lost on BP recompile or node re-init. The force's Initialize(Context) runs on the evaluating worker thread before its first use.
	 */
	int64 RequestTransientExternalForce(FInstancedStruct&& InForce, float InLifetimeSeconds, int64 InHandleId = 0);

	/**
	 * 実行時専用の一時突風をリクエストする。任意スレッド可で、Mutex 保護されたキューへパラメータだけを積む。
	 * BP再コンパイルやノード再初期化で失われる。外力の Initialize(Context) は、最初に使う前に評価中のワーカースレッドで呼ばれる。
	 * Request a runtime-only transient gust. Callable from any thread; only parameters are queued under a mutex.
	 * Lost on BP recompile or node re-init. The force's Initialize(Context) runs on the evaluating worker thread before its first use.
	 */
	int64 RequestTransientGust(float Strength, float RiseTime, float DecayTime,
	                           const FVector& GustDirection, int32 InheritForceIndex = INDEX_NONE,
	                           float HoldTime = 0.0f, int64 InHandleId = 0, bool bRealTimeEnvelope = false);

	// 実行中またはキュー済みの一時外力をハンドル単位で停止する。任意スレッド可。
	void RequestStopTransientExternalForce(int64 HandleId, float BlendOutTime);

	/**
	 * キュー済み一時外力を worker で取り込み、寿命切れを掃除する。worker 専用で 1 evaluate 1 回だけ呼ぶ。
	 * BP再コンパイルやノード再初期化で失われる。外力の Initialize(Context) は、最初に使う前に評価中のワーカースレッドで呼ばれる。
	 * Consume queued transient forces on the worker and remove expired entries. Worker-only; call once per evaluate.
	 * Lost on BP recompile or node re-init. The force's Initialize(Context) runs on the evaluating worker thread before its first use.
	 */
	void ConsumeAndRemoveExpiredTransientExternalForces(float InFrameDeltaTime);

	/**
	 * 物理設定への一時倍率をリクエストする。任意スレッド可で、Mutex 保護されたキューへ積む。
	 * ベースの設定値は書き換えず、有効な間だけ各ボーンの実効値へ倍率を乗算するため、期間終了後は常に元の挙動へ戻る。
	 * BP再コンパイルやノード再初期化で失われる。
	 * Request a temporary multiplier for the physics settings. Callable from any thread; it is queued under a mutex.
	 * The base settings are never rewritten: the multipliers are applied to each bone's effective values only while the
	 * multiplier is alive, so the original behavior always comes back once it ends.
	 * Lost on BP recompile or node re-init.
	 */
	int64 RequestStartPhysicsSettingsMultiplier(const FKawaiiPhysicsSettingsMultiplier& InScale, float RiseTime, float HoldTime,
	                                     float DecayTime, int64 InHandleId = 0, bool bInfiniteHold = false);

	// 実行中またはキュー済みの物理設定倍率をハンドル単位で停止する。任意スレッド可。
	void RequestStopPhysicsSettingsMultiplier(int64 HandleId, float BlendOutTime);

	/**
	 * 外部駆動の物理設定倍率を設定する。任意スレッド可で、Mutex 保護されたキューへ積む。
	 * 呼び出し側が同じハンドルで Alpha を押し込み続ける用途向けで、内部時間では終了せず Stop またはリース失効でフェードする。
	 * HandleId=0 またはキュー無効時は false。Alpha は 0..1 にクランプされ、同一ハンドルの未評価 Push は最新値へ集約される。
	 * Request an externally driven multiplier for the physics settings. Callable from any thread; it is queued under a mutex.
	 * Intended for callers that keep pushing Alpha with the same handle. It does not end by internal time and fades only by Stop or lease expiration.
	 * Returns false for HandleId=0 or an invalid queue. Alpha is clamped to 0..1, and pending pushes with the same handle are coalesced to the latest value.
	 */
	bool RequestPushPhysicsSettingsMultiplier(const FKawaiiPhysicsSettingsMultiplier& InScale, float InAlpha, int64 InHandleId,
	                                       int32 LeaseEvaluations = 0, float LeaseExpireBlendOutTime = 0.2f);

	/**
	 * キュー済みの物理設定倍率を worker で取り込み、経過時間を進めて期限切れを掃除する。
	 * worker 専用で 1 evaluate 1 回だけ、UpdatePhysicsSettingsOfModifyBones の前に呼ぶ。
	 * Consume queued physics settings multipliers on the worker, advance their elapsed time and sweep expired entries.
	 * Worker-only; call once per evaluate, before UpdatePhysicsSettingsOfModifyBones.
	 * @return アクティブな倍率が1件以上あるか / whether at least one multiplier is active
	 */
	bool ConsumeAndAdvancePhysicsSettingsMultipliers(float InFrameDeltaTime);

	// UpdatePhysicsSettingsOfModifyBones を走らせるべきかの判定（EvaluateSkeletalControl_AnyThread とテストハーネスで共有）
	bool ShouldUpdatePhysicsSettings(const bool bHasActiveSettingsMultiplier) const
	{
		// bUpdatePhysicsSettingsInGame が無効でも、倍率の有効中と終了直後の1回は更新してベース値へ戻す
		return !bInitPhysicsSettings || bUpdatePhysicsSettingsInGame || bPhysicsSettingsRefreshRequested ||
			bHasActiveSettingsMultiplier || bPhysicsSettingsMultiplierAppliedLastUpdate;
	}

	/**
	* EXPERIMENTAL: 外力のプリセット。BP・C++で独自のプリセットを追加可能(Instanced Property)
	* 注意：AnimNodeをクリック or ABPをコンパイルしないと正常に動作しません
	* External force presets (experimental). You can add your own presets in BP or C++.
	* Note: If you do not click on AnimNode or compile ABP, it will not work properly.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Instanced, Category = "Force > External Force",
		meta=(DisplayName="CustomExternalForces(EXPERIMENTAL)"))
	TArray<TObjectPtr<UKawaiiPhysics_CustomExternalForce>> CustomExternalForces;

	/** 
	* レベル上の各コリジョンとの判定を行うフラグ。有効にすると物理処理の負荷が大幅に上がります
	* Flag for collision detection with each collision on the level. Enabling this will significantly increase the load of physics processing.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision > World Collision", meta = (PinHiddenByDefault))
	bool bAllowWorldCollision = false;


	/** WorldCollision と Simple World Collision で独自のコリジョン設定を使用するフラグ / Flag to use custom collision settings in WorldCollision and Simple World Collision */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision > World Collision",
		meta = (PinHiddenByDefault, InlineEditConditionToggle))
	bool bOverrideCollisionParams = false;
	/** 
	* SkeletalMeshComponentが持つコリジョン設定ではなく、独自のコリジョン設定をWorldCollisionで使用する際に設定。Simple World Collision はこの ObjectType をコリジョンチャンネルとして使います
	* Use custom collision settings in WorldCollision instead of the collision settings set in SkeletalMeshComponent. Simple World Collision uses this ObjectType as its collision channel.
	*/
	UPROPERTY(EditAnywhere, Category = "Collision > World Collision",
		meta = (PinHiddenByDefault, EditCondition = "bOverrideCollisionParams", DisplayName=
			"Override SkelComp Collision Params"))
	FBodyInstance CollisionChannelSettings;

	/** 
	* WorldCollisionにて、SkeletalMeshComponentが持つコリジョン(PhysicsAsset)を無視するフラグ
	* In WorldCollision, Flag to ignore collisions for SkeletalMeshComponent(PhysicsAsset) in WorldCollision
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision > World Collision",
		meta = (PinHiddenByDefault, EditCondition = "bAllowWorldCollision"))
	bool bIgnoreSelfComponent = true;

	/** 
	* WorldCollisionにて、SkeletalMeshComponentが持つコリジョン(PhysicsAsset)を無視する設定（骨）
	* In WorldCollision, set to ignore collision (PhysicsAsset) of SkeletalMeshComponent using bone
	*/
	UPROPERTY(EditAnywhere, Category = "Collision > World Collision", meta = (EditCondition = "!bIgnoreSelfComponent"))
	TArray<FBoneReference> IgnoreBones;

	/** 
	* WorldCollisionにて、SkeletalMeshComponentが持つコリジョン(PhysicsAsset)を無視する設定（骨名のプリフィックス）
	* In WorldCollision, set to ignore collision (PhysicsAsset) of SkeletalMeshComponent using bone name prefix
	*/
	UPROPERTY(EditAnywhere, Category = "Collision > World Collision", meta = (EditCondition = "!bIgnoreSelfComponent"))
	TArray<FName> IgnoreBoneNamePrefix;

	/**
	* GameThreadで定期収集したレベル上のsimple collisionをトレースなしで適用します。World Collisionより大幅に低負荷ですが、薄い壁・高速移動では World Collision(sweep) の併用を推奨します。
	* Applies level simple collision gathered periodically on the GameThread without traces. Much cheaper than World Collision, but using it with World Collision (sweep) is recommended for thin walls or fast movement.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision > Simple World Collision",
		meta = (PinHiddenByDefault, DisplayName = "Use Simple World Collision"))
	bool bUseSimpleWorldCollision = false;

	/**
	* シンプルワールドコリジョンの収集間隔（秒）。0の場合は毎フレーム収集します。収集済みコンポーネントの位置更新は毎フレーム行われます。
	* Gather interval for Simple World Collision in seconds. 0 gathers every frame. Already gathered component transforms are updated every frame.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision > Simple World Collision",
		meta = (PinHiddenByDefault, EditCondition = "bUseSimpleWorldCollision && SimpleWorldCollisionSource != EKawaiiPhysicsSimpleWorldCollisionSource::Shared", ClampMin = "0.0", ClampMax = "10.0",
		DisplayName = "Gather Interval", Units = "s"))
	float SimpleWorldCollisionGatherInterval = 0.2f;

	/**
	* シンプルワールドコリジョンが反応するオブジェクトタイプ。空の場合は WorldStatic + WorldDynamic を使用します。収集されるのは、これらのタイプに属し、かつ所有 SkeletalMeshComponent の ObjectType（Override SkelComp Collision Params 有効時はその ObjectType）を Block するコンポーネントだけです。Overlap / Ignore 応答（トリガー等）は収集しません。
	* Object types used by Simple World Collision. Empty means WorldStatic + WorldDynamic. Only components of these types that Block the owning SkeletalMeshComponent's ObjectType (or the ObjectType from Override SkelComp Collision Params when enabled) are gathered. Overlap / Ignore responses (triggers, etc.) are never gathered.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision > Simple World Collision",
		meta = (PinHiddenByDefault, EditCondition = "bUseSimpleWorldCollision && SimpleWorldCollisionSource != EKawaiiPhysicsSimpleWorldCollisionSource::Shared", DisplayName = "Object Types"))
	TArray<TEnumAsByte<EObjectTypeQuery>> SimpleWorldCollisionObjectTypes;

	/**
	* Simple World Collision で Convex コリジョンに使う形状。既定の Convex Hull は実形状の平面セットをそのまま使い、ハル情報を取得できない場合や平面数が Max Convex Planes を超える場合は Bounding Box で代用します。
	* Shape used for convex collision in Simple World Collision. The default Convex Hull uses the actual plane set, falling back to the bounding box when hull data is unavailable or the plane count exceeds Max Convex Planes.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision > Simple World Collision",
		meta = (PinHiddenByDefault, EditCondition = "bUseSimpleWorldCollision && SimpleWorldCollisionSource != EKawaiiPhysicsSimpleWorldCollisionSource::Shared", DisplayName = "Convex Shape"))
	EKawaiiPhysicsSimpleWorldConvexFallbackShape SimpleWorldCollisionConvexFallbackShape =
		EKawaiiPhysicsSimpleWorldConvexFallbackShape::ConvexHull;

	/** シンプルワールドコリジョンの収集半径を上書きする / Override the Simple World Collision gather radius */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision > Simple World Collision",
		meta = (PinHiddenByDefault, InlineEditConditionToggle, EditCondition = "bUseSimpleWorldCollision && SimpleWorldCollisionSource != EKawaiiPhysicsSimpleWorldCollisionSource::Shared"))
	bool bOverrideSimpleWorldCollisionGatherRadius = false;

	/**
	* シンプルワールドコリジョンの収集半径のオーバーライド。無効時または 0 のときは、SkeletalMesh の Bounds の半径と Project Settings の倍率から自動算出します。
	* Override for the Simple World Collision gather radius. When disabled or 0, it is calculated automatically from the SkeletalMesh bounds radius and the scale in Project Settings.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision > Simple World Collision",
		meta = (PinHiddenByDefault, EditCondition = "bOverrideSimpleWorldCollisionGatherRadius", ClampMin = "0",
		DisplayName = "Gather Radius", Units = "cm"))
	float SimpleWorldCollisionGatherRadius = 200.0f;

	/**
	* 所有 Actor の地面情報（IKawaiiPhysicsGroundProvider → CharacterMovementComponent の CurrentFloor）があればそれを使い、無ければ下方向トレース 1 本で地面を求め、薄い Box コリジョンとして扱います。Landscape や Complex コリジョンのみの床でも有効です。
	* Uses the owner's ground info when available (IKawaiiPhysicsGroundProvider, then CharacterMovementComponent CurrentFloor); otherwise fires one downward trace. The ground is treated as a thin box collision. Works on Landscape and complex-collision-only floors.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision > Simple World Collision",
		meta = (PinHiddenByDefault, EditCondition = "bUseSimpleWorldCollision && SimpleWorldCollisionSource != EKawaiiPhysicsSimpleWorldCollisionSource::Shared", DisplayName = "Ground Collision"))
	bool bSimpleWorldCollisionGroundCollision = true;

	/**
	* Simple World Collision で収集した周囲の SkeletalMeshComponent との当たり方。None / Bounding Box / Physics Asset から選びます。
	* How Simple World Collision collides with gathered SkeletalMeshComponents: None, Bounding Box, or Physics Asset.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision > Simple World Collision",
		meta = (PinHiddenByDefault, EditCondition = "bUseSimpleWorldCollision && SimpleWorldCollisionSource != EKawaiiPhysicsSimpleWorldCollisionSource::Shared", DisplayName = "Skeletal Mesh Collision"))
	EKawaiiPhysicsSimpleWorldSkeletalMeshCollision SimpleWorldCollisionSkeletalMeshCollision =
		EKawaiiPhysicsSimpleWorldSkeletalMeshCollision::None;

	/**
	* 実験的な機能です。次の版で設定や挙動が変わることがあります。 / Experimental: settings and behavior may change in a future version.
	* シンプルワールドコリジョンの収集元。Shared のとき、既存の収集設定 7 項目（Gather Interval 〜 Skeletal Mesh Collision）は Publisher 側の設定が使われ、このノードの値は無視されます。Auto のときは Local フォールバック時にだけ使われます。Shared Tag が未設定なら警告を出して Local として動作します。
	* Source for Simple World Collision. In Shared mode, the seven gather settings (Gather Interval through Skeletal Mesh Collision) use the Publisher settings and this node's values are ignored. In Auto mode, they are used only for Local fallback. When Shared Tag is None, a warning is logged and the node runs as Local.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision > Simple World Collision",
		meta = (PinHiddenByDefault, EditCondition = "bUseSimpleWorldCollision", DisplayName = "Source (Experimental)"))
	EKawaiiPhysicsSimpleWorldCollisionSource SimpleWorldCollisionSource =
		EKawaiiPhysicsSimpleWorldCollisionSource::Local;

	/**
	* 実験的な機能です。次の版で設定や挙動が変わることがあります。 / Experimental: settings and behavior may change in a future version.
	* Shared / Auto で読む Kawaii Physics Shared Publisher の共有タグ。Shared のとき、既存の収集設定 7 項目（Gather Interval 〜 Skeletal Mesh Collision）は Publisher 側の設定が使われ、このノードの値は無視されます。Auto のときは Local フォールバック時にだけ使われます。Shared Tag が未設定なら警告を出して Local として動作します。
	* Shared tag for the Kawaii Physics Shared Publisher read by Shared / Auto. In Shared mode, the seven gather settings (Gather Interval through Skeletal Mesh Collision) use the Publisher settings and this node's values are ignored. In Auto mode, they are used only for Local fallback. When Shared Tag is None, a warning is logged and the node runs as Local.
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Collision > Simple World Collision",
		meta = (PinHiddenByDefault, EditCondition = "bUseSimpleWorldCollision && SimpleWorldCollisionSource != EKawaiiPhysicsSimpleWorldCollisionSource::Local", DisplayName = "Shared Tag (Experimental)"))
	FGameplayTag SimpleWorldCollisionSharedTag;

	/**
	* ExternalForceなどで使用するフィルタリング用タグ
	* Tag for filtering of ExternalForce etc
	*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Tag")
	FGameplayTag KawaiiPhysicsTag;

	/**
	* 物理制御対象ボーンのランタイムキャッシュ。Initialize_AnyThread で毎回再構築されるため非シリアライズ(Transient)。
	* Runtime cache of bones under physics control. Rebuilt every Initialize_AnyThread, so it is Transient (not serialized).
	*/
	UPROPERTY(Transient, BlueprintReadWrite, Category = "Bones")
	TArray<FKawaiiPhysicsModifyBone> ModifyBones;

	UPROPERTY(BlueprintReadOnly, Category = "Kawaii Physics")
	float DeltaTime = 0.0f;

private:
	void ResetTransientRuntimeState();

	/**
	* コリジョン球がボーン間の隙間を埋めるのに必要なダミーボーン数（半径ベースの被覆数）を計算。
	* Calculates how many inter-bone dummy bones are needed so collision spheres cover the gap (radius-based coverage count).
	*/
	int32 CalcInterBoneDummyCoverageCount(float Distance, float AvgRadius) const;

	/**
	* Inserts inter-bone dummy bones before recursively adding the real child bone.
	*/
	int32 InsertInterBoneDummyBones(TArray<FKawaiiPhysicsModifyBone>& InModifyBones,
	                               FComponentSpacePoseContext& Output,
	                               const FBoneContainer& BoneContainer,
	                               const FReferenceSkeleton& RefSkeleton,
	                               int32 ParentModifyBoneIndex,
	                               int32 ChildBoneIndex,
	                               TArray<int32>& OutInsertedInterBoneDummyIndices) const;

	/**
	* 親と任意の子位置の間にインターボーンダミーを挿入するコア処理（実子ボーン／末端ダミー共用）
	* Core routine that inserts inter-bone dummies between a parent and an explicit child transform.
	* Used both by the real-child path and the terminal tip-dummy path.
	* @return 最後に挿入したダミーのインデックス（0個なら ParentModifyBoneIndex） / index of the last inserted dummy (or ParentModifyBoneIndex when none)
	*/
	int32 InsertInterBoneDummyBonesCore(TArray<FKawaiiPhysicsModifyBone>& InModifyBones,
	                                    int32 ParentModifyBoneIndex,
	                                    const FVector& ChildLocation,
	                                    const FQuat& ChildRotation,
	                                    const FVector& ChildScale,
	                                    float Distance,
	                                    TArray<int32>& OutInsertedInterBoneDummyIndices) const;

	/**
	* Finalizes inter-bone dummy metadata after the real child bone has been added.
	*/
	void FinalizeInterBoneDummyBones(TArray<FKawaiiPhysicsModifyBone>& InModifyBones,
	                                 const TArray<int32>& InsertedInterBoneDummyIndices,
	                                 int32 ChildModifyBoneIndex) const;

	/**
	* Removes inserted inter-bone dummy bones when the real child bone cannot be added.
	*/
	void RollbackInterBoneDummyBones(TArray<FKawaiiPhysicsModifyBone>& InModifyBones,
	                                 int32 ParentModifyBoneIndex,
	                                 const TArray<int32>& InsertedInterBoneDummyIndices) const;

	/**
	 * Flag indicating whether the physics settings have been initialized.
	 */
	bool bInitPhysicsSettings = false;

	/**
	 * 前回の更新で倍率が適用されていたか。終了直後にもう1回だけ更新を走らせ、ベース値へ確実に戻すために使う
	 * Whether a scale multiplier was applied on the previous update. Used to run one more update right after it ends so the
	 * base values are guaranteed to be restored.
	 */
	bool bPhysicsSettingsMultiplierAppliedLastUpdate = false;

	/**
	 * Transform of the skeletal component in last frame.
	 */
	FTransform PreSkelCompTransform;

	/**
	 * 直前に評価したフレームの Component の Transform。テレポート判定を 1 フレームの移動量で行うために使う。
	 * PreSkelCompTransform はステップが走らないフレームの移動を繰り越すため、TimeScale が小さいと複数フレーム分が溜まる。
	 * Component transform of the previously evaluated frame. Teleport detection uses it to judge one frame of movement,
	 * because PreSkelCompTransform carries movement over frames without a step and accumulates several frames at a low TimeScale.
	 */
	FTransform PrevFrameSkelCompTransform;

	/**
	* Vector representing the movement of the skeletal component.
	*/
	FVector SkelCompMoveVector = FVector::ZeroVector;

	/**
	 * Quaternion representing the rotation of the skeletal component.
	 */
	FQuat SkelCompMoveRotation = FQuat::Identity;

	/**
	 * Flag indicating whether to reset or skip the dynamics.
	 */
	ETeleportType TeleportType = ETeleportType::None;

	/**
	 * Flag indicating whether to reset the dynamics.
	 */
	FVector GravityInSimSpace = FVector::ZeroVector;

	// Cached simple external force in current SimulationSpace (computed once per SimulateModifyBones)
	FVector SimpleExternalForceInSimSpace = FVector::ZeroVector;
	// PreApply 前の入力を保持し、固定サブステップでは基準ボーンの変換だけを掛ける / Inputs cached before PreApply for base bone substeps
	FVector GravityInComponentSpace = FVector::ZeroVector;
	FVector SimpleExternalForceInComponentSpace = FVector::ZeroVector;
	
	/**
	 *	 The last simulation space used for the physics simulation.
	 */
	EKawaiiPhysicsSimulationSpace LastSimulationSpace = EKawaiiPhysicsSimulationSpace::ComponentSpace;
	
	/**
	 * Previous frame's Base bone space to component space transform
	 */
	FTransform PrevBaseBoneSpace2ComponentSpace = FTransform::Identity;
	// 固定サブステップ中の前後の基準ボーン変換 / Base bone transforms bracketing the current fixed substep
	FTransform BaseBoneStepPrevToComponent = FTransform::Identity;
	FTransform BaseBoneStepComponentToCurrent = FTransform::Identity;
	bool bUseBaseBoneStepTransforms = false;
	// 外力の PreApply を回す評価番号。0 は未準備として予約する。
	uint32 ExternalForcePreApplySerial = 0;

#if !UE_BUILD_SHIPPING
	// --- 警告ログ用診断 / Diagnostics for warning logs ---
	// 警告ログのノード特定用にGameThread(OnInitializeAnimInstance)で1回だけ収集する識別名（AnyThreadからのUObjectアクセス回避）
	// Identifying names collected once on GameThread (OnInitializeAnimInstance) for warning logs (avoids UObject access on AnyThread)
	FName CachedAnimInstanceClassName;
	FName CachedComponentName;
	FName CachedOwnerActorName;
	// SimulationBaseBone無効警告をノードごと1回だけ出すためのガード / Guard to log the invalid SimulationBaseBone warning once per node
	bool bSimBaseBoneInvalidWarned = false;
	// MirrorDataTable用Skeleton欠落警告をノードごと1回だけ出すためのガード / Guard to log the missing Skeleton warning for MirrorDataTable once per node
	bool bMirrorSkeletonMissingWarned = false;
	// BoneForwardAxis不一致警告をノードごと1回だけ出すためのガード / Guard to log the BoneForwardAxis mismatch warning once per node
	bool bAngleLimitForwardAxisWarned = false;
	// TimeScale が MaxSubsteps を超えて時間を捨てた警告をノードごと1回だけ出すためのガード / Guard to log the TimeScale dropped-time warning once per node
	bool bTimeScaleDroppedTimeWarned = false;
	// 非有限値からの復帰警告をノードごと1回だけ出すためのガード / Guard to log the non-finite recovery warning once per node
	bool bNonFiniteStateWarned = false;
#endif

	// PIE caches only skeleton-derived mirror tables. Immutable snapshots are safe across copied nodes.
#if WITH_EDITOR
	bool bCacheMirrorTablesForPIE = false;
	TSharedPtr<const FKawaiiPhysicsMirrorTableCache, ESPMode::ThreadSafe> CachedMirrorTables;
#endif

	// --- Shared Collision ---
	// Subsystemとowner ActorはGameThread(OnInitializeAnimInstance)で1回解決してキャッシュする（Evaluate(AnyThread)での
	// GetWorld/GetSubsystem/GetOwnerナビゲーション回避）。ファミリーrootはアタッチ変更追従のためEvaluate側で都度解決する。
	// Subsystem/owner cached once on the GameThread; the family root is re-resolved each attempt in Evaluate to follow runtime attachment changes.
	TWeakObjectPtr<UKawaiiPhysicsSharedCollisionSubsystem> CachedSharedCollisionSubsystem;
	TWeakObjectPtr<AActor> CachedSharedCollisionOwnerActor;

	// 共有コリジョン用キャッシュ（Evaluate(AnyThread)で初期化・参照。Subsystemはロックでスレッドセーフ）
	// Cached shared collision pointers (initialized and referenced in Evaluate on AnyThread; the subsystem is lock-protected)
	TSharedPtr<FKawaiiPhysicsSharedCollisionEntry> CachedSharedCollisionEntry;
	TSharedPtr<FKawaiiPhysicsSharedCollisionSourceSlot> CachedSourceSlot;
	bool bSharedCollisionInitialized = false;
	bool bSharedCollisionNeedsReinit = false;
	int32 SharedCollisionInitRetryCount = 0;
	bool bSharedCollisionInitWarningLogged = false;

	// 共有コリジョンワーク配列（シミュレーション空間に変換済み）
	// Shared collision working arrays (converted to simulation space)
	TArray<FSphericalLimit> SharedSphericalLimits;
	TArray<FCapsuleLimit> SharedCapsuleLimits;
	TArray<FTaperedCapsuleLimit> SharedTaperedCapsuleLimits;
	TArray<FBoxLimit> SharedBoxLimits;
	TArray<FPlanarLimit> SharedPlanarLimits;

	// ReadMergedの結果を受け取るキャッシュ。メンバに持たせてフレーム間で確保済みメモリを使い回す
	// Cached ReadMerged result (member variable to reuse capacity across frames)
	FKawaiiPhysicsSharedCollisionData SharedCollisionMergedData;

	// Publish時に使い回す一時バッファ。Slot側のBufferと中身を入れ替える(swap)ことで前フレームに確保したメモリが戻り、毎フレームのメモリ確保を避けられる
	// Scratch for Publish (swap-based, reuses capacity across frames to avoid per-frame allocation on the source)
	FKawaiiPhysicsSharedCollisionData SharedCollisionPublishScratch;

	// --- Simple World Collision ---
	// GameThread(OnInitializeAnimInstance)で解決したSkelCompキー。WorkerではdereferenceせずSubsystemキーとしてのみ使う
	// SkelComp key resolved on the GameThread; worker uses it only as a subsystem key and does not dereference it
	TWeakObjectPtr<const USkeletalMeshComponent> CachedSimpleWorldCollisionSkelComp;
	TSharedPtr<FKawaiiPhysicsSimpleWorldCollisionEntry> CachedSimpleWorldEntry;
	FKawaiiPhysicsSimpleWorldCollisionDesc LastSentSimpleWorldDesc;
	FKawaiiPhysicsSimpleWorldRegistryKey SimpleWorldReaderKey;
	FKawaiiPhysicsSimpleWorldRegistryKey SimpleWorldSharedKey;
	// reader 警告用にキー設定時へキャッシュした KeyObject 名（Worker で UObject を触らない）
	// KeyObject name cached when the reader key is set, so worker-side warnings never dereference the UObject
	FName SimpleWorldReaderKeyObjectName;
	EKawaiiPhysicsSimpleWorldCollisionSource SimpleWorldResolvedSource =
		EKawaiiPhysicsSimpleWorldCollisionSource::Local;
	EKawaiiPhysicsSimpleWorldCollisionSource InitializedSimpleWorldSource =
		EKawaiiPhysicsSimpleWorldCollisionSource::Local;
	FGameplayTag InitializedSimpleWorldSharedTag;
	int32 SimpleWorldAutoResolveCountdown = 0;
	bool bSimpleWorldDescSent = false;
	bool bSimpleWorldCollisionInitialized = false;
	bool bSimpleWorldReaderMode = false;
	// SimpleWorld 半径警告チェックが完了済みか / Whether the SimpleWorld radius warning check has completed
	bool bSimpleWorldRadiusChecked = false;
	// 半径チェックを全ゼロ姿勢で持ち越した回数。上限に達したら退化チェーンとみなして完了扱いにする / Number of radius-check deferrals due to all-zero pose. Reaching the cap marks the check done (degenerate chain)
	uint8 SimpleWorldRadiusCheckDeferrals = 0;
	// 前回読み取った形状 Slot の Publish serial（0 は未読） / Last read shape Slot publish serial (0 means unread)
	uint64 LastReadSimpleWorldShapeSerial = 0;
	// 前回読み取った GroundSlot の Publish serial（0 は未読） / Last read GroundSlot publish serial (0 means unread)
	uint64 LastReadSimpleWorldGroundSerial = 0;
	// 前回読み取ったファミリーメンバー Slot の Publish serial 合計（0 は未読） / Last read family-member Slot publish serial sum (0 means unread)
	uint64 LastReadSimpleWorldMemberSerialSum = 0;
	int32 SimpleWorldReaderRetryCount = 0;
	bool bSimpleWorldReaderWarningLogged = false;
#if !UE_BUILD_SHIPPING
	bool bSimpleWorldInvalidSharedTagWarningLogged = false;
#endif
#if WITH_DEV_AUTOMATION_TESTS
	TSharedPtr<FKawaiiPhysicsSimpleWorldCollisionEntry> SimpleWorldAutomationLocalEntry;
	TSharedPtr<FKawaiiPhysicsSimpleWorldCollisionEntry> SimpleWorldAutomationSharedEntry;
	// InitializeSimpleWorldCollisionが実処理に入った回数。reader再試行スロットルの効きをテストから数えるための診断専用カウンタ
	// Number of times InitializeSimpleWorldCollision entered its real work; diagnostics-only counter so tests can verify the reader retry throttle
	int32 NumSimpleWorldInitializeAttempts = 0;
#endif
	// 形状 Slot 用のワールド空間スクラッチ / World-space scratch for the shape Slot
	FKawaiiPhysicsSharedCollisionData SimpleWorldMergedScratch;
	// GroundSlot 用のワールド空間スクラッチ / World-space scratch for the GroundSlot
	FKawaiiPhysicsSharedCollisionData SimpleWorldGroundScratch;

	// シンプルワールドコリジョンワーク配列（シミュレーション空間に変換済み）
	// Simple world collision working arrays (converted to simulation space)
	TArray<FSphericalLimit> SimpleWorldSphericalLimits;
	TArray<FCapsuleLimit> SimpleWorldCapsuleLimits;
	TArray<FTaperedCapsuleLimit> SimpleWorldTaperedCapsuleLimits;
	TArray<FBoxLimit> SimpleWorldBoxLimits;
	// 地面専用のシンプルワールド Box 配列（0 または 1 要素） / Dedicated SimpleWorld ground box array (zero or one element)
	TArray<FBoxLimit> SimpleWorldGroundBoxLimits;
	TArray<FKawaiiPhysicsConvexLimit> SimpleWorldConvexLimits;

	// 風の乱数(gust/cone)をフレーム単位でキャッシュしサブステップ間で同一値を使う（NumStep非依存＝フレームレート非依存）
	// Cache wind randomness (gust/cone) per frame, shared across substeps (frame-rate independent)
	mutable uint64 CachedWindNoiseFrame = 0;
	mutable FQuat CachedWindNoiseRotation = FQuat::Identity;
	mutable float CachedWindGustFactor = 1.0f;

	/**
	 * WindDirectionalSource の風の受け渡し。Scene の風源はゲームスレッドでしか安全に読めないため、
	 * 評価の最後に問い合わせ位置を書き、次の PreUpdate（GameThread）で問い合わせ、評価中は結果だけを読む。
	 * PreUpdate と評価は同じフレーム内で重ならないので、ロックは不要。
	 * Hand-off of the WindDirectionalSource wind. Wind sources in the Scene are safe to read only on the game thread,
	 * so the evaluation writes the query positions at its end, the next PreUpdate (game thread) runs the queries,
	 * and the evaluation reads only the results. PreUpdate and the evaluation never overlap, so no lock is needed.
	 */
	struct FWindSampleState
	{
		// 評価 → PreUpdate：問い合わせ位置（コンポーネント空間）。PreUpdate で、その時点のコンポーネントの変換を掛けて
		// ワールド位置にする（移動中や評価が飛んだ後も、今の位置で問い合わせるため）。BoneComponentPositions は PerBone のときだけ
		// Evaluation -> PreUpdate: query positions in component space. PreUpdate applies the component transform of that
		// moment, so the query follows a moving component and skipped evaluations. BoneComponentPositions only for PerBone
		TArray<FVector> BoneComponentPositions;
		FVector CenterComponentPosition = FVector::ZeroVector;
		bool bHasCenterComponentPosition = false;
		// コンポーネントが分からないときの代わり（評価時のコンポーネントの変換） / Fallback when no component is given (component transform at evaluation)
		FTransform EvaluatedComponentToWorld = FTransform::Identity;
		// 直前の評価で風を使ったか（一時外力の Wind など、設定からは分からない利用も拾う）
		// Whether the last evaluation used the wind (also catches uses not visible in settings, such as a transient Wind force)
		bool bUsedInLastEvaluation = false;

		// PreUpdate → 評価：問い合わせ結果（ワールド空間）。ボーンごとの結果は BoneComponentPositions と同じ並び
		// PreUpdate -> evaluation: query results in world space. Per-bone results follow BoneComponentPositions
		TArray<FVector> BoneDirections;
		TArray<float> BoneSpeeds;
		FVector CenterDirection = FVector::ZeroVector;
		float CenterSpeed = 0.0f;
		bool bHasCenterSample = false;
	};
	FWindSampleState WindSample;
	// この評価で風の取得結果を読んだか / Whether this evaluation read a wind sample
	mutable bool bWindSampleReadThisEvaluation = false;

	// --- World Collision ランタイムキャッシュ / World Collision runtime caches ---
	// IgnoreBoneNamePrefix のFString版（ホットパスでのFName::ToString回避。AdjustByWorldCollisionで遅延再構築）
	// FString versions of IgnoreBoneNamePrefix (avoids FName::ToString in the hot path; lazily rebuilt in AdjustByWorldCollision)
	TArray<FString> IgnoreBoneNamePrefixStrings;
	TArray<FName> IgnoreBoneNamePrefixCache;
	// sweep結果を受け取る使い回しバッファ（フレーム間で確保済みメモリを再利用） / Sweep-result scratch (reuses capacity across frames)
	TArray<FHitResult> WorldCollisionHitsScratch;
	// World Collision クエリ設定のホイスト済みキャッシュ（SimulateModifyBones冒頭で構築、サブステップ×ボーン間で再利用） / Hoisted world-collision query setup (built at the start of SimulateModifyBones, reused across substeps and bones)
	FCollisionQueryParams WorldCollisionQueryParamsCache;
	ECollisionChannel WorldCollisionTraceChannelCache = ECC_WorldStatic;
	FCollisionResponseParams WorldCollisionResponseParamsCache;

	// bridge dummy feedback の集計用使い回しバッファ（端点index→押し出し/重み）。SimulateOnce毎のTMap確保を避け、
	// フレーム間で確保済みメモリを再利用する。 / Bridge-dummy feedback accumulation scratch (endpoint index -> push/weight);
	// avoids the per-SimulateOnce TMap allocation and reuses capacity across frames.
	TArray<FVector> BridgeFeedbackPushScratch;
	TArray<float> BridgeFeedbackWeightScratch;
	// コリジョン専用ダミーの押し出しを実ボーンへ返すときの、子ボーンごとの補正量（大きさが最大のもの）
	// Per child bone correction (the largest one) when collision-only dummies feed their push back to real bones
	TArray<FVector> CollisionOnlyDummyCorrectionScratch;
	// コリジョン直前の位置（コリジョン専用ダミーがコリジョン自身で押された分を求めるため）
	// Locations just before collision (to get how far collision itself pushed each collision-only dummy)
	TArray<FVector> CollisionOnlyDummyPreCollisionScratch;
	// ModifyBones にボーン間のダミーがあるか（無ければコリジョン専用ダミーのフィードバックを丸ごと飛ばす）
	// Whether ModifyBones has inter-bone dummies (the collision-only dummy feedback is skipped entirely when not)
	bool bHasInterBoneDummies = false;

	/**
	* Stores the delta time from the previous frame.
	*/
	float DeltaTimeOld = 0.0f;

	// ===== 固定タイムステップ・サブステップ化（UKawaiiPhysicsDeveloperSettings 連動） =====
	// Fixed-timestep substepping (driven by UKawaiiPhysicsDeveloperSettings)
	// 未消費の実時間 / Unconsumed real time
	float SubstepAccumulator = 0.0f;
	// このフレームの実dt（DeltaTimeとは別に保持） / This frame's real dt (kept separate from DeltaTime)
	float FrameDeltaTime = 0.0f;
	// 毎フレーム1回キャッシュする設定 / Settings cached once per frame
	bool bUseFixedSubsteppingCached = false;
	int32 MaxSubstepsCached = 4;
	// サブステップ実行中フラグ＆固定dt（GetStepDeltaTime が参照） / Substep-in-progress flag & fixed dt (read by GetStepDeltaTime)
	bool bInSubstep = false;
	float StepDeltaTime = 0.0f;
	// ポーズ補間・出力補間用：前フレームのポーズ目標と直近ステップのオフセットが有効か（初回/リセット後は現在値で初期化）
	// Pose & output interpolation: whether the previous-frame pose target and latest step offsets are valid
	// (init to current on first frame / after reset)
	bool bSubstepPoseInitialized = false;
	// このフレームで消費した実時間割合(0..1)。PreSkelCompTransform をこの割合だけ前進させ、未消費の
	// component 移動を次にステップが走るフレームへ繰り越す（NumSteps==0 では0で据え置き）。legacy/teleport時は1。
	// Fraction of elapsed real time consumed this frame (0..1). PreSkelCompTransform advances by this fraction so
	// unconsumed component movement carries to the next stepping frame (0 holds it when NumSteps==0). 1 for legacy/teleport.
	float PreSkelCompTransformConsumeFraction = 1.0f;

	// WarmUp() のループ中だけ true。外力は永続クロックの前進を抑制する
	// True only inside the WarmUp() loop; external forces suppress persistent clock advances
	bool bIsWarmingUp = false;
	// GameThread で取得し、共有風の Worker 評価で使うゲーム内時刻 / Game time cached on the game thread for shared wind evaluation.
	TOptional<double> SharedWindGameTimeSeconds;
	TWeakObjectPtr<UWorld> SharedWindWorld;
	uint32 SharedWindClockGeneration = 0;
	float CachedWorldGravityZ = 0.0f;
	bool bHasCachedWorldGravityZ = false;

#if WITH_EDITORONLY_DATA
	bool bEditing = false;
	double LastEvaluatedTime = 0.0;
#endif

public:
	FAnimNode_KawaiiPhysics();

	// FAnimNode_Base interface
	virtual void UpdateInternal(const FAnimationUpdateContext& Context) override;
	virtual void GatherDebugData(FNodeDebugData& DebugData) override;
	virtual void Initialize_AnyThread(const FAnimationInitializeContext& Context) override;
	virtual void CacheBones_AnyThread(const FAnimationCacheBonesContext& Context) override;
	virtual bool NeedsDynamicReset() const override { return true; }
	virtual void ResetDynamics(ETeleportType InTeleportType) override;
	virtual bool HasPreUpdate() const override { return true; }
	virtual void PreUpdate(const UAnimInstance* InAnimInstance) override;

	/**
	 * PreUpdate（GameThread）で WindDirectionalSource から取得した風を返す。評価中（AnyThread）に呼ぶ。
	 * WindSampleMode が PerBone で、ボーンごとの結果がそろっていればそのボーンの値、そうでなければノード中心の値を返す。
	 * Returns the WindDirectionalSource wind sampled in PreUpdate (game thread). Call during evaluation (any thread).
	 * Returns the bone's own sample when WindSampleMode is PerBone and per-bone results are available,
	 * otherwise the sample at the node center.
	 * @return 風が取得できていない（Scene が無いなど）場合は false / False when no wind was sampled (no Scene, etc.)
	 */
	bool GetWindSample(int32 ModifyBoneIndex, FVector& OutWorldDirection, float& OutSpeed) const;
	// GameThreadで1回だけ呼ばれる初期化。警告ログ用の識別名収集とbEditing判定 / One-time game-thread initialization for diagnostics and editor state.
	virtual bool NeedsOnInitializeAnimInstance() const override { return true; }
	virtual void OnInitializeAnimInstance(const FAnimInstanceProxy* InProxy, const UAnimInstance* InAnimInstance) override;
	// End of FAnimNode_Base interface

	// FAnimNode_SkeletalControlBase interface
	virtual void EvaluateSkeletalControl_AnyThread(FComponentSpacePoseContext& Output,
	                                               TArray<FBoneTransform>& OutBoneTransforms) override;
	virtual bool IsValidToEvaluate(const USkeleton* Skeleton, const FBoneContainer& RequiredBones) override;
	// End of FAnimNode_SkeletalControlBase interface

#if WITH_EDITORONLY_DATA

	bool IsRecentlyEvaluated() const
	{
		return (FPlatformTime::Seconds() - LastEvaluatedTime) < 0.1;
	}
#endif

	/**
	 * Gets the vector representing the movement of the skeletal component.
	 *
	 * @return The vector representing the movement of the skeletal component.
	 */
	const FVector& GetSkelCompMoveVector() const;

	/**
	 * Gets the quaternion representing the rotation of the skeletal component.
	 *
	 * @return The quaternion representing the rotation of the skeletal component.
	 */
	const FQuat& GetSkelCompMoveRotation() const;

	/**
	 * Gets the delta time from the previous frame.
	 *
	 * @return The delta time from the previous frame.
	 */
	float GetDeltaTimeOld() const;

	int32 GetEffectiveTargetFramerate() const
	{
		return FMath::Max(1, TargetFramerate);
	}

	/**
	 * dt に掛ける TimeScale を返す。ピン経由では ClampMin / ClampMax を通らないため、ここで 0.01〜10 に丸め、非有限は 1 とする。
	 * 0 を許さないのは、時間が止まるとポーズや Component の動きだけが進み、再開時にまとめて揺れになるため。
	 * Returns the TimeScale applied to dt. Pin values bypass ClampMin / ClampMax, so this clamps to 0.01-10 and treats non-finite values as 1.
	 * 0 is not allowed because a stopped clock lets only the pose and component move, and that motion kicks the bones on resume.
	 */
	float GetEffectiveTimeScale() const
	{
		return FMath::IsFinite(TimeScale) ? FMath::Clamp(TimeScale, 0.01f, 10.0f) : 1.0f;
	}

	/**
	 * シミュレーションで使用すべき dt を返す。サブステップ実行中は固定 dt（FixedDt）、
	 * それ以外は実フレーム dt（DeltaTime）。重力・積分・外力クラスはこれを参照する。
	 * Returns the dt the simulation should use: the fixed dt while substepping, otherwise the real
	 * frame dt. Gravity / integration / external-force classes read this instead of DeltaTime.
	 */
	float GetStepDeltaTime() const
	{
		return bInSubstep ? StepDeltaTime : DeltaTime;
	}

	/**
	 * WarmUp() のループ中かどうかを返す。warm-up は 1 回の評価内で外力の PreApply を WarmUpFrames 回呼ぶため、
	 * 共有クロックのような永続的な時間を進める外力はこれを見て前進を抑制する。
	 * Returns whether the WarmUp() loop is running. Warm-up calls each external force's PreApply WarmUpFrames
	 * times within a single evaluation, so forces that advance persistent time (e.g. a shared clock) hold still.
	 */
	bool IsWarmingUp() const
	{
		return bIsWarmingUp;
	}

	const TOptional<double>& GetSharedWindGameTimeSeconds() const { return SharedWindGameTimeSeconds; }
	uint32 GetSharedWindClockGeneration() const { return SharedWindClockGeneration; }
	float GetWorldGravityZ() const;

	/**
	 * 現在読み込んでいるシンプルワールドコリジョン形状数を返す。
	 * Returns the number of Simple World Collision shapes currently read by this node.
	 */
	int32 GetNumSimpleWorldColliders() const
	{
		return SimpleWorldSphericalLimits.Num()
			+ SimpleWorldCapsuleLimits.Num()
			+ SimpleWorldTaperedCapsuleLimits.Num()
			+ SimpleWorldBoxLimits.Num()
			+ SimpleWorldGroundBoxLimits.Num()
			+ SimpleWorldConvexLimits.Num();
	}

	EKawaiiPhysicsSimpleWorldCollisionSource GetSimpleWorldResolvedSource() const
	{
		return SimpleWorldResolvedSource;
	}

	/**
	 * GameThreadでキャッシュした Shared Collision Subsystem を返す。Workerから新規解決しないための診断/API用。
	 * Returns the Shared Collision Subsystem cached on the GameThread. Intended for diagnostics/API without resolving it on workers.
	 */
	UKawaiiPhysicsSharedCollisionSubsystem* GetSharedCollisionSubsystem() const
	{
		return CachedSharedCollisionSubsystem.Get();
	}

	/**
	 * GameThreadでキャッシュした Shared Collision owner Actor を返す。WorkerからGetOwnerを呼ばないための診断/API用。
	 * Returns the Shared Collision owner Actor cached on the GameThread. Intended for diagnostics/API without calling GetOwner on workers.
	 */
	AActor* GetSharedCollisionOwnerActor() const
	{
		return CachedSharedCollisionOwnerActor.Get();
	}

	/**
	 * Get Transform from BaseBoneSpace to ComponentSpace.
	 */
	FTransform GetBaseBoneSpace2ComponentSpace() const
	{
		if (SimulationSpace == EKawaiiPhysicsSimulationSpace::BaseBoneSpace)
		{
			return CurrentEvalSimSpaceCache.TargetSpaceToComponent;
		}

		return FTransform::Identity;
	}

	/**
	 * 直近の評価で使ったシミュレーション空間→コンポーネント空間の変換を返す。まだ評価されていなければ Identity を返し bOutEvaluated を偽にする。
	 * Returns the simulation-space-to-component-space transform used by the latest evaluation. Returns Identity and sets bOutEvaluated to false when the node has not been evaluated yet.
	 */
	FTransform GetSimulationSpace2ComponentSpace(bool& bOutEvaluated) const
	{
		bOutEvaluated = bHasCurrentEvalSimSpaceCache;
		return bHasCurrentEvalSimSpaceCache ? CurrentEvalSimSpaceCache.TargetSpaceToComponent : FTransform::Identity;
	}

	// 共有コリジョンとシンプルワールドコリジョンの作業配列（シミュレーション空間）。診断用 / Shared and simple world collision working arrays (simulation space), for diagnostics
	const TArray<FSphericalLimit>& GetSharedSphericalLimits() const { return SharedSphericalLimits; }
	const TArray<FCapsuleLimit>& GetSharedCapsuleLimits() const { return SharedCapsuleLimits; }
	const TArray<FTaperedCapsuleLimit>& GetSharedTaperedCapsuleLimits() const { return SharedTaperedCapsuleLimits; }
	const TArray<FBoxLimit>& GetSharedBoxLimits() const { return SharedBoxLimits; }
	const TArray<FPlanarLimit>& GetSharedPlanarLimits() const { return SharedPlanarLimits; }
	const TArray<FSphericalLimit>& GetSimpleWorldSphericalLimits() const { return SimpleWorldSphericalLimits; }
	const TArray<FCapsuleLimit>& GetSimpleWorldCapsuleLimits() const { return SimpleWorldCapsuleLimits; }
	const TArray<FTaperedCapsuleLimit>& GetSimpleWorldTaperedCapsuleLimits() const { return SimpleWorldTaperedCapsuleLimits; }
	const TArray<FBoxLimit>& GetSimpleWorldBoxLimits() const { return SimpleWorldBoxLimits; }
	const TArray<FBoxLimit>& GetSimpleWorldGroundBoxLimits() const { return SimpleWorldGroundBoxLimits; }
	const TArray<FKawaiiPhysicsConvexLimit>& GetSimpleWorldConvexLimits() const { return SimpleWorldConvexLimits; }

	/**
	 * 統合後の BoneConstraint（BoneConstraints＋DataAsset＋自動ダミー拘束。InitBoneConstraints の結果）を返す。
	 * Returns the merged bone constraints (BoneConstraints + data asset + automatic dummy constraints, as built by InitBoneConstraints).
	 */
	const TArray<FModifyBoneConstraint>& GetMergedBoneConstraints() const { return MergedBoneConstraints; }

	/**
	 * 角度制限とボーン長復元の対象か。ソルバーとプレビューで同じ判定を使う
	 * Whether the bone receives the angle limit and bone length restore. Shared by the solver and the preview.
	 */
	bool IsAngleLimitTargetBone(const FKawaiiPhysicsModifyBone& Bone) const
	{
		return !Bone.bSkipSimulate && !Bone.bBridgeDummy && !(bBoneSubdivisionCollisionOnly && Bone.bInterBoneDummy);
	}

	/**
	 * 角度制限、ボーン長・出力長の復元、Simulate の Stiffness・外力、EditMode プレビューの基準親を返す。
	 * コリジョン専用のボーン間ダミーは全実ボーンの積分後に配置されるため、直後のダミーを親にすると前ステップの位置を読む。
	 * Returns the reference parent for angle limits, bone/output length restore, Simulate stiffness and external forces, and EditMode preview.
	 * Collision-only inter-bone dummies are placed after all real bones are integrated; using the immediate dummy parent would read its previous-step position.
	 */
	int32 GetAngleLimitParentIndex(const FKawaiiPhysicsModifyBone& Bone) const
	{
		const int32 ParentIndex = Bone.ParentIndex;
		if (bBoneSubdivisionCollisionOnly && ModifyBones.IsValidIndex(ParentIndex) &&
			ModifyBones[ParentIndex].bInterBoneDummy)
		{
			return ModifyBones[ParentIndex].InterBoneRealParentIndex;
		}
		return ParentIndex;
	}

	/**
	 * Per Axis の角度制限で、BoneForwardAxis がポーズ方向と揃っていない実ボーンの数を返す
	 * Returns how many real bones have a BoneForwardAxis that does not follow the pose direction under the per-axis angle limit.
	 */
	int32 CountAngleLimitForwardAxisMismatches() const;

	// Given a bone index, get the transform in the currently selected simulation space
	FTransform GetBoneTransformInSimSpace(FComponentSpacePoseContext& Output,
	                                      const FCompactPoseBoneIndex& BoneIndex) const;

	// BoneSpace外力が使うボーンTransformを解決。dummyは実親基準、非dummyでもLODでculledされた実ボーンは
	// 無効indexになるため、両者ともガードする（無効→Identity、クラッシュ回避）。
	// Resolve the bone transform used by bone-space external forces. Dummies use their real parent; non-dummy
	// real bones can also be LOD-culled (invalid compact-pose index), so guard both (invalid -> Identity, no crash).
	FTransform ResolveExternalForceBoneTransform(FComponentSpacePoseContext& Output,
	                                             const FKawaiiPhysicsModifyBone& Bone,
	                                             const FKawaiiPhysicsModifyBone& ParentBone) const;

	// Convert a transform from one simulation space to another (internal cache-aware)
	FTransform ConvertSimulationSpaceTransform(FComponentSpacePoseContext& Output,
	                                           EKawaiiPhysicsSimulationSpace From,
	                                           EKawaiiPhysicsSimulationSpace To,
	                                           const FTransform& InTransform) const;

	// Convert a vector from one simulation space to another (internal cache-aware)
	FVector ConvertSimulationSpaceVector(FComponentSpacePoseContext& Output,
	                                     EKawaiiPhysicsSimulationSpace From,
	                                     EKawaiiPhysicsSimulationSpace To,
	                                     const FVector& InVector) const;

	// 外力の PreApply を回す現在の評価番号。0 は未準備を表す。
	uint32 GetExternalForcePreApplySerial() const { return ExternalForcePreApplySerial; }
	// 現在ステップの変換の使用状態。サブステップの中でだけ意味があり、PreApply では使わない。
	bool IsUsingBaseBoneStepTransforms() const { return bUseBaseBoneStepTransforms; }
	FVector ConvertComponentVectorToSimulationSpace(FComponentSpacePoseContext& Output,
	                                               const FVector& InVector) const;

	// Convert a location from one simulation space to another (internal cache-aware)
	FVector ConvertSimulationSpaceLocation(FComponentSpacePoseContext& Output,
	                                       EKawaiiPhysicsSimulationSpace From,
	                                       EKawaiiPhysicsSimulationSpace To,
	                                       const FVector& InLocation) const;

	// Convert a rotation from one simulation space to another (internal cache-aware)
	FQuat ConvertSimulationSpaceRotation(FComponentSpacePoseContext& Output,
	                                     EKawaiiPhysicsSimulationSpace From,
	                                     EKawaiiPhysicsSimulationSpace To,
	                                     const FQuat& InRotation) const;

	void ConvertSimulationSpace(FComponentSpacePoseContext& Output,
	                            EKawaiiPhysicsSimulationSpace From,
	                            EKawaiiPhysicsSimulationSpace To);

protected:
	/**
	 * Gets the forward vector of a bone based on its rotation.
	 *
	 * @param Rotation The quaternion representing the bone's rotation.
	 * @return The forward vector of the bone.
	 */
	FVector GetBoneForwardVector(const FQuat& Rotation) const;

	// FAnimNode_SkeletalControlBase interface
	virtual void InitializeBoneReferences(const FBoneContainer& RequiredBones) override;
	// End of FAnimNode_SkeletalControlBase interface

	/**
	 * Initializes the modify bones array with the current pose context and bone container.
	 *
	 * @param Output The component space pose context.
	 * @param BoneContainer The bone container containing bone hierarchy information.
	 */
	void InitModifyBones(FComponentSpacePoseContext& Output, const FBoneContainer& BoneContainer);

	/**
	 * Initializes the sync rotation bones for the physics simulation.
	 */
	void InitSyncBones(FComponentSpacePoseContext& Output);

	/**
	* Initializes a sync bone for the physics simulation.
	*/
	void InitSyncBone(FComponentSpacePoseContext& Output, const FBoneContainer& BoneContainer,
	                  FKawaiiPhysicsSyncBone& SyncBone);

	/**
	 * BoneSubdivision由来の内部dummyをSyncBoneの子ターゲット/Previewから除外するか判定する。
	 * Returns true when an internal BoneSubdivision dummy should stay out of SyncBone child targets/previews.
	 */
	bool IsExcludedFromSyncBoneChildTarget(const FKawaiiPhysicsModifyBone& Bone) const;

	/**
	 * SyncBoneの子ターゲットを収集する。内部dummyは飛ばすが、その子孫探索は継続する。
	 * Collects SyncBone child targets while skipping internal dummies but still traversing their descendants.
	 */
	void CollectSyncBoneChildTargets(FKawaiiPhysicsSyncTargetRoot& TargetRoot);

	/**
	 * SyncBone適用後にBoneSubdivision由来dummyのPoseを実親/実子から再補間する。
	 * Rebuilds BoneSubdivision dummy poses from their real endpoints after SyncBone moves target poses.
	 */
	void UpdateSubdivisionDummyPoseAfterSyncBones(const FBoneContainer& BoneContainer);

	/**
	 * 分割末端(tip) dummyのPoseを実親(ancestor)から計算する。UpdateModifyBonesPoseTransformと
	 * UpdateSubdivisionDummyPoseAfterSyncBonesで共有。
	 * Computes a subdivided tip-dummy pose from its real ancestor. Shared by UpdateModifyBonesPoseTransform
	 * and UpdateSubdivisionDummyPoseAfterSyncBones.
	 */
	void UpdateTipDummyPose(FKawaiiPhysicsModifyBone& Bone);

	/**
	 * inter-bone dummyのPoseを実親・実子から補間する（LODで実子が無効な場合は親へフォールバック）。
	 * 上記2関数で共有し、LODフォールバックの実装漏れを防ぐ。
	 * Interpolates an inter-bone dummy pose from its real endpoints (falls back to the parent when the real
	 * child is LOD-culled). Shared by the two functions above to prevent missing the LOD fallback.
	 */
	void UpdateInterBoneDummyPose(FKawaiiPhysicsModifyBone& Bone, const FBoneContainer& BoneContainer);

	/**
	 * Initializes the bone constraints for the physics simulation.
	 */
	void InitBoneConstraints();

	/**
	* 横方向Constraintに沿ってコリジョンセンサーとなるbridge dummyをModifyBonesに追加する（元Constraintは温存）。
	* 実ボーンへのフィードバックは毎フレームの直接変位転送(SimulateModifyBones)が担う。
	* Adds bridge collision-SENSOR dummies along horizontal constraints to ModifyBones (original constraints kept intact).
	* Feedback to the real bones is the per-frame direct displacement transfer in SimulateModifyBones.
	* InitBoneConstraints末尾から呼ばれる（ModifyBonesとMergedBoneConstraintsが構築済みであること） / Called at the end of InitBoneConstraints (after ModifyBones & MergedBoneConstraints are built).
	*/
	void InsertBridgeDummiesForConstraints();

	/**
	 * Applies the data asset to LimitData.
	 *
	 * @param RequiredBones The bone container containing the required bones.
	 */
	void ApplyLimitsDataAsset(const FBoneContainer& RequiredBones);

	/**
	 * Applies the physics asset to LimitData.
	 *
	 * @param RequiredBones The bone container containing the required bones.
	 */
	void ApplyPhysicsAsset(const FBoneContainer& RequiredBones);

	/**
	 * MirrorDataTableForLimitsに基づき既存コリジョンをミラー先ボーンへ複製してLimitsDataへ追加。ApplyLimitsDataAsset / ApplyPhysicsAssetの後に呼ぶこと
	 * Duplicates existing collisions onto mirrored bones and appends them to the merged LimitsData arrays. Must be called after ApplyLimitsDataAsset / ApplyPhysicsAsset.
	 */
	void ApplyMirrorLimits(const FBoneContainer& RequiredBones);

	/**
	 * Applies the bone constraint data asset to BoneConstraints.
	 *
	 * @param RequiredBones The bone container containing the required bones.
	 */
	void ApplyBoneConstraintDataAsset(const FBoneContainer& RequiredBones);

	/**
	 * Adds a modify bone to the modify bones array.
	 *
	 * @param InModifyBones The array of modify bones to add to.
	 * @param Output The component space pose context.
	 * @param BoneContainer The bone container containing bone hierarchy information.
	 * @param RefSkeleton The reference skeleton containing bone hierarchy information.
	 * @param BoneIndex The index of the bone to add.
	 * @param InExcludeBones The array of bones to exclude.
	 * @return The index of the added modify bone.
	 */
	int32 AddModifyBone(TArray<FKawaiiPhysicsModifyBone>& InModifyBones, FComponentSpacePoseContext& Output,
	                    const FBoneContainer& BoneContainer,
	                    const FReferenceSkeleton& RefSkeleton, int32 BoneIndex,
	                    const TArray<FBoneReference>& InExcludeBones);

	/**
	* Collects the indices of all child bones for a given parent bone index.
	*
	* @param RefSkeleton The reference skeleton containing bone hierarchy information.
	* @param ParentBoneIndex The index of the parent bone.
	* @param Children An array to store the indices of the child bones.
	* @return The number of child bones collected.
	*/
	int32 CollectChildBones(const FReferenceSkeleton& RefSkeleton, int32 ParentBoneIndex,
	                        TArray<int32>& Children) const;
	/**
	 * Calculates the length of a bone from the root and updates the total bone length.
	 *
	 * @param Bone The bone to calculate the length for.
	 * @param InModifyBones An array of bones to modify.
	 * @param RefBonePose The reference bone pose.
	 * @param TotalBoneLength The total length of all bones.
	 */
	void CalcBoneLength(FKawaiiPhysicsModifyBone& Bone, TArray<FKawaiiPhysicsModifyBone>& InModifyBones,
	                    const TArray<FTransform>& RefBonePose, float& TotalBoneLength);

	/**
	 * Updates the physics settings for all modified bones based on the current physics settings and curves.
	 */
	void UpdatePhysicsSettingsOfModifyBones();

	/**
	 * 実行中の全倍率を合成した実効倍率を返す。成分ごとに Lerp(1.0, Scale, α) の積で、α はボーンに依存しない
	 * Returns the effective multipliers of every active multiplier combined: per component, the product of Lerp(1.0, Scale, α).
	 * α does not depend on the bone.
	 */
	FKawaiiPhysicsSettingsMultiplier ComputeEffectivePhysicsSettingsMultiplierScale() const;

	/**
	 * Updates the spherical limits for the given bones.
	 *
	 * @param Limits An array of spherical limits to update.
	 * @param Output The pose context.
	 * @param BoneContainer The bone container.
	 * @param ComponentTransform The component transform.
	 */
	void UpdateSphericalLimits(TArray<FSphericalLimit>& Limits, FComponentSpacePoseContext& Output,
	                           const FBoneContainer& BoneContainer, const FTransform& ComponentTransform) const;

	/**
	 * Updates the capsule limits for the given bones.
	 *
	 * @param Limits An array of capsule limits to update.
	 * @param Output The pose context.
	 * @param BoneContainer The bone container.
	 * @param ComponentTransform The component transform.
	 */
	void UpdateCapsuleLimits(TArray<FCapsuleLimit>& Limits, FComponentSpacePoseContext& Output,
	                         const FBoneContainer& BoneContainer, const FTransform& ComponentTransform) const;

	/**
	 * Updates the tapered capsule limits for the given bones.
	 *
	 * @param Limits An array of tapered capsule limits to update.
	 * @param Output The pose context.
	 * @param BoneContainer The bone container.
	 * @param ComponentTransform The component transform.
	 */
	void UpdateTaperedCapsuleLimits(TArray<FTaperedCapsuleLimit>& Limits, FComponentSpacePoseContext& Output,
	                                const FBoneContainer& BoneContainer, const FTransform& ComponentTransform) const;

	/**
	 * Updates the box limits for the given bones.
	 *
	 * @param Limits An array of box limits to update.
	 * @param Output The pose context.
	 * @param BoneContainer The bone container.
	 * @param ComponentTransform The component transform.
	 */
	void UpdateBoxLimits(TArray<FBoxLimit>& Limits, FComponentSpacePoseContext& Output,
	                     const FBoneContainer& BoneContainer, const FTransform& ComponentTransform) const;

	/**
	 * Updates the planar limits for the given bones.
	 *
	 * @param Limits An array of planar limits to update.
	 * @param Output The pose context.
	 * @param BoneContainer The bone container.
	 * @param ComponentTransform The component transform.
	 */
	void UpdatePlanarLimits(TArray<FPlanarLimit>& Limits, FComponentSpacePoseContext& Output,
	                        const FBoneContainer& BoneContainer, const FTransform& ComponentTransform) const;

	/**
	 * 共有コリジョンのEntry/Slotを初期化する。Evaluate(Worker)から呼ばれる。
	 * GameThreadでキャッシュ済みのSubsystem/owner Actorを使い、Registry/SlotはSubsystem内のFRWLockで保護されるためWorkerから安全。
	 * 制限: TWeakObjectPtr::Get / AActor::GetAttachParentActor を read-only で触るため、並列eval中はアタッチ階層が不変かつ
	 * GCが走らない前提に依存する（eval中のアタッチ変更や、ウィンドソース/コリジョンの動的増減は非対応）。
	 * Initialize shared collision entry and source slot, using the GameThread-cached subsystem/owner actor.
	 * Called from Evaluate on the worker thread; the registry/slot is lock-protected so this is thread-safe.
	 * Limitation: it reads TWeakObjectPtr::Get / AActor::GetAttachParentActor and assumes the attach hierarchy is
	 * immutable and GC does not run during parallel eval (re-attaching, or adding/removing wind sources/colliders
	 * mid-eval, is not supported).
	 */
	void InitializeSharedCollision();
	void UpdateSharedCollisionRegistration();

	/**
	 * 計算済みコリジョンをSubsystemに公開する（AnyThread）
	 * Write computed collision data to the SharedCollisionSubsystem as source (any thread)
	 */
	void WriteSharedCollisionToSubsystem(FComponentSpacePoseContext& Output, const FTransform& ComponentTransform);

	/**
	 * 共有コリジョンを読み取り、シミュレーション空間に変換する（AnyThread）
	 * Read shared collision and convert to simulation space (any thread)
	 */
	void UpdateSharedCollisionLimits(FComponentSpacePoseContext& Output);

	/**
	 * シンプルワールドコリジョンのEntryを初期化する（AnyThread）
	 * Initialize the Simple World Collision entry (any thread)
	 */
	void InitializeSimpleWorldCollision();

	void ResolveSimpleWorldCollisionSource(uint64 CurrentFrame);
	bool IsSharedProviderAlive(const FKawaiiPhysicsSimpleWorldRegistryKey& Key, uint64 CurrentFrame) const;

	/**
	 * provider不在のShared readerが今回の評価で再初期化を試みてよいかを返す（AnyThread）
	 * Returns whether a provider-less Shared reader may retry initialization on this evaluation (any thread)
	 */
	bool ShouldRetrySimpleWorldReaderInitialize() const;

	/**
	 * 現在の設定からシンプルワールドコリジョンのDescを構築する（AnyThread、UObjectをdereferenceしない）
	 * Build the Simple World Collision Desc from current settings (any thread; does not dereference UObject)
	 */
	FKawaiiPhysicsSimpleWorldCollisionDesc BuildSimpleWorldCollisionDesc() const;

	/**
	 * シンプルワールドコリジョンを読み取り、シミュレーション空間に変換する（AnyThread）
	 * bInitializeAlreadyAttempted は「この評価でEvaluate側が既にInitializeSimpleWorldCollisionを試みた」ことを示し、
	 * trueならEntry未取得のreader再試行をここでは行わない（1評価あたりInitializeは最大1回）
	 * Read Simple World Collision and convert to simulation space (any thread).
	 * bInitializeAlreadyAttempted tells this function that Evaluate already tried InitializeSimpleWorldCollision on this
	 * evaluation; when true the reader retry is skipped here, so initialization runs at most once per evaluation.
	 */
	void UpdateSimpleWorldCollisionLimits(FComponentSpacePoseContext& Output, bool bInitializeAlreadyAttempted = false);

	/**
	 * SimpleWorld の収集半径がチェーン到達距離を覆うか 1 回だけ確認する（AnyThread）
	 * Checks once whether the SimpleWorld gather radius covers the chain reach (any thread)
	 */
	void CheckSimpleWorldGatherRadius(FComponentSpacePoseContext& Output);

	/**
	 * シンプルワールドコリジョンのDesc登録を解除する（AnyThread）
	 * Remove this node's Simple World Collision desc (any thread)
	 */
	void ReleaseSimpleWorldCollision();

	/**
	 * Updates the pose transform for all modified bones.
	 *
	 * @param Output The pose context.
	 * @param BoneContainer The bone container.
	 */
	void UpdateModifyBonesPoseTransform(FComponentSpacePoseContext& Output, const FBoneContainer& BoneContainer);

	/**
	 * Applies the movement of SyncBones to target bones.
	 * @param Output The pose context.
	 * @param BoneContainer The bone container.
	 */
	void ApplySyncBones(FComponentSpacePoseContext& Output, const FBoneContainer& BoneContainer);
	

	/**
	 * Updates the skeletal component movement vector and rotation.
	 *
	 * @param ComponentTransform The current component transform.
	 */
	void UpdateSkelCompMove(FComponentSpacePoseContext& Output, const FTransform& ComponentTransform);

	/**
	 * 評価の最後に PreSkelCompTransform を今回消費した割合だけ前進させる。テレポートしたフレームは全量前進させ、
	 * テレポート分の移動を次フレームへ繰り越さない。
	 * Advances PreSkelCompTransform by the fraction consumed this evaluation. On a teleport frame it advances fully so
	 * no part of the teleport movement carries over to the next frame.
	 *
	 * @param ComponentTransform 現在のコンポーネント変換 / The current component transform.
	 * @param bTeleportedThisFrame このフレームでテレポートを検出したか / Whether a teleport was detected this frame.
	 */
	void AdvancePreSkelCompTransform(const FTransform& ComponentTransform, bool bTeleportedThisFrame);

	// 基準ボーンの未消費移動を時間割合で補間する / Interpolate unconsumed base bone movement by elapsed-time fraction
	static FTransform ComputeBaseBoneStepTransform(const FTransform& Previous, const FTransform& Current, float Fraction);
	void AdvanceBaseBoneConsumedTransform(const FTransform& Current, float ConsumedFraction, bool bDiscard);

	/**
	 * Simulates the physics for all modified bones.
	 *
	 * @param Output The pose context.
	 * @param ComponentTransform The component transform.
	 */
	void SimulateModifyBones(FComponentSpacePoseContext& Output,
	                         const FTransform& ComponentTransform);

private:
	// 各ボーンの bSkipSimulate を決める。出力処理が根元ボーンを親なしとして扱うのに使うので、シミュレーションしないフレームでも呼ぶ / Resolve simulation skip flags. The output pass relies on them to treat root bones as parentless, so this also runs on frames that do not simulate
	void ResolveSkipSimulateFlags();

	// 固定サブステップの積算結果 / Fixed-substep accumulation result
	struct FKawaiiPhysicsSubstepPlan
	{
		float FixedDt;
		float RawElapsed;
		float DroppedTime;
		float RemainingAccumulator;
		float MoveFrac;
		float ConsumeFraction;
		int32 NumSteps;
	};

	// 固定サブステップの積算を計算する / Compute fixed-substep accumulation without changing node state
	static FKawaiiPhysicsSubstepPlan ComputeSubstepPlan(float InSubstepAccumulator, float InFrameDeltaTime,
		int32 InMaxSubsteps, int32 InTargetFramerate);

	// ポーズ補間とシミュレーションを進める / Advance pose interpolation and simulation steps
	void StepSubsteps(FComponentSpacePoseContext& Output, const FTransform& ComponentTransform,
		const USkeletalMeshComponent* SkelComp);

	// 物理設定の更新ゲートを適用する / Apply the physics settings update gate
	bool ApplyPhysicsSettingsUpdateGate();

	// SimpleWorld コリジョンを準備する / Prepare SimpleWorld collision
	void PrepareSimpleWorldCollision(FComponentSpacePoseContext& Output);

protected:
	/**
	 * シミュレーションの1ステップ分（Simulate ループ＋ダミー配置＋コリジョン＋拘束＋長さ復元）を
	 * 現在の GetStepDeltaTime() で1回実行する。SimulateModifyBones から legacy で1回、
	 * サブステップ時は固定 dt で複数回呼ばれる。
	 * Runs ONE simulation step (Simulate loop + dummy placement + collision + constraints + length restore)
	 * at the current GetStepDeltaTime(). Called once (legacy) or N times (fixed substepping) from SimulateModifyBones.
	 */
	void SimulateOnce(FComponentSpacePoseContext& Output, const FTransform& ComponentTransform,
	                  const USkeletalMeshComponent* SkelComp);

	/**
	 * Restores bone lengths and limits, then places collision-only subdivision dummies between real endpoints.
	 * ボーン長と制限を復元し、コリジョン専用の分割ダミーを実端点間に再配置する。
	 */
	void RestoreBoneLengthsAndLimits();
	void ApplyBridgeDummyCollisionFeedback();

	/**
	 * コリジョン専用モードで、コリジョンに押されたダミーの変位を実ボーン（区間の子）へ返す。
	 * 長さ復元はダミーを実端点の間に置き直すため、返さないと押し出しが消える。
	 * 親を固定して子を R/α 動かすと、区間がちょうど押されたダミーを通る（R = ダミー - 現在の実端点での補間位置）。
	 * Feeds the displacement of collision-pushed dummies back to the real bones (the segment child) in
	 * collision-only mode. The length restore re-places dummies between the real endpoints, so without this the
	 * push is lost. Moving the child by R/alpha with the parent fixed makes the segment pass through the pushed dummy
	 * (R = dummy - interpolation at the current real endpoints).
	 * コリジョンで押されたダミーだけを対象にし、押された向きの未解消分だけを返す（端点自身の押し出しを打ち消さない）。
	 * Only dummies that collision pushed count, and only the unresolved part along their push is fed back, so the
	 * endpoints' own pushes are never undone.
	 */
	void ApplyCollisionOnlyDummyFeedback();
	/** コリジョン直前に、コリジョン専用ダミーの位置を控える / Records collision-only dummy locations just before collision */
	void CaptureCollisionOnlyDummyPreCollision();
	/** ModifyBones を作ったあとに、ボーン間のダミーがあるかを記録し直す / Re-records whether ModifyBones has inter-bone dummies */
	void UpdateHasInterBoneDummies();

	/**
	 * Simulates the physics for a single bone.
	 *
	 * @param Bone The bone to simulate.
	 * @param ComponentTransform The component transform.
	 * @param Exponent The exponent for the simulation.
	 * @param SkelComp The skeletal mesh component.
	 * @param Output The pose context.
	 */
	void Simulate(FKawaiiPhysicsModifyBone& Bone, const FTransform& ComponentTransform,
	              const float& Exponent, const USkeletalMeshComponent* SkelComp,
	              FComponentSpacePoseContext& Output);

	// ===== 物理計算の各ステップ（引数に FComponentSpacePoseContext を取らない。Simulate() から呼ばれる）=====
	// Each physics step; takes no FComponentSpacePoseContext. Called from Simulate().

	/** このステップの速度を作る（速度の再構成→減衰→+wind→重力）。ユーザー外力(ApplyToVelocity)の前に呼ぶ。 */
	FVector ComputeVerletStepVelocity(FKawaiiPhysicsModifyBone& Bone, const FVector& WindVelocity);

	/** Verlet ステップ後半。ComputeVerletStepVelocity が作り、外力フック(ApplyToVelocity)で調整された後の
	 *  速度から位置を更新する（Location += Velocity * GetStepDeltaTime()）。 */
	void IntegrateVerletStepPosition(FKawaiiPhysicsModifyBone& Bone, const FVector& Velocity);

	/** simple external force（速度の計算を通さない位置オフセット。位置空間の後処理。加えた分は次のステップの速度に残る）。 */
	void ApplySimpleExternalForce(FKawaiiPhysicsModifyBone& Bone);

	/** ComponentSpace/WorldSpace の world 移動追従（BaseBoneSpace は Simulate() 側で別処理、Output依存）。 */
	void ApplyWorldMoveFollowNonBaseBone(FKawaiiPhysicsModifyBone& Bone);

	/** Pull to Pose Location（剛性）。 */
	void ApplyStiffnessPull(FKawaiiPhysicsModifyBone& Bone, const FKawaiiPhysicsModifyBone& ParentBone, float Exponent);

	// 自動テスト用アクセサ。private/protected の sim 状態・物理計算・コリジョン関数へアクセスする。
	// Shipping/Test（WITH_DEV_AUTOMATION_TESTS==0）では宣言ごと除外し、出荷ビルドにテスト表面を残さない。
	// Test-only accessor for private/protected sim state, core functions, and collision functions.
	// Stripped in Shipping/Test (WITH_DEV_AUTOMATION_TESTS==0); leaves no test surface in shipping builds.
#if WITH_DEV_AUTOMATION_TESTS
	friend struct FKawaiiPhysicsTestAccessor;
#endif

	// World Collision クエリ設定のキャッシュを構築（SimulateModifyBones冒頭で毎フレーム1回） / Build hoisted world-collision query caches (once per frame at the start of SimulateModifyBones)
	void PrepareWorldCollisionQueryCaches(const USkeletalMeshComponent* OwningComp);

	/**
	 * Adjusts the bone position based on world collision.
	 *
	 * スレッド安全性・制限: Worker(Evaluate)スレッドから同期sweep(SweepSingle/MultiByChannel)を呼ぶ。
	 * 並列eval中はphysics sceneがread-safeである前提に依存し、コリジョン構成の動的変更中は非対応。
	 * Thread-safety / limitation: called from the worker (Evaluate) thread and issues synchronous sweeps
	 * (SweepSingle/MultiByChannel). It assumes the physics scene is read-safe during parallel eval, and
	 * does not support the collision setup being changed dynamically mid-eval.
	 *
	 * @param Bone The bone to adjust.
	 * @param OwningComp The owning skeletal mesh component.
	 */
	void AdjustByWorldCollision(FComponentSpacePoseContext& Output, FKawaiiPhysicsModifyBone& Bone,
	                            const USkeletalMeshComponent* OwningComp);

	/**
	 * Adjusts the bone position based on spherical collision limits.
	 *
	 * @param Bone The bone to adjust.
	 * @param Limits An array of spherical limits.
	 */
	void AdjustBySphereCollision(FKawaiiPhysicsModifyBone& Bone, TArray<FSphericalLimit>& Limits);

	// コリジョン形状の派生値キャッシュを再計算 / Recompute derived-value caches of collision shapes
	void PrepareCollisionShapeCaches();
	void CapturePlanarCollisionStep();
	void AdjustPlanarCollisionOutput(FKawaiiPhysicsModifyBone& Bone);

	/**
	 * Adjusts the bone position based on capsule collision limits.
	 *
	 * @param Bone The bone to adjust.
	 * @param Limits An array of capsule limits.
	 */
	void AdjustByCapsuleCollision(FKawaiiPhysicsModifyBone& Bone, TArray<FCapsuleLimit>& Limits);

	/**
	 * Adjusts the bone position based on tapered capsule collision limits.
	 *
	 * @param Bone The bone to adjust.
	 * @param Limits An array of tapered capsule limits.
	 */
	void AdjustByTaperedCapsuleCollision(FKawaiiPhysicsModifyBone& Bone, TArray<FTaperedCapsuleLimit>& Limits);

	/**
	 * Adjusts the bone position based on box collision limits.
	 *
	 * @param Bone The bone to adjust.
	 * @param Limits An array of box limits.
	 */
	void AdjustByBoxCollision(FKawaiiPhysicsModifyBone& Bone, TArray<FBoxLimit>& Limits);

	/**
	 * Adjusts the bone position based on convex collision limits.
	 *
	 * @param Bone The bone to adjust.
	 * @param Limits An array of convex limits.
	 */
	void AdjustByConvexCollision(FKawaiiPhysicsModifyBone& Bone, TArray<FKawaiiPhysicsConvexLimit>& Limits);

	/**
	 * Adjusts the bone position based on planar collision limits.
	 *
	 * @param Bone The bone to adjust.
	 * @param Limits An array of planar limits.
	 */
	void AdjustByPlanarCollision(FKawaiiPhysicsModifyBone& Bone, TArray<FPlanarLimit>& Limits,
	                             bool bOnlyOvertake = false);

	/**
	 * Adjusts the bone position based on angle limits.
	 *
	 * @param Bone The bone to adjust.
	 * @param ParentBone The parent bone.
	 */
	void AdjustByAngleLimit(
		FKawaiiPhysicsModifyBone& Bone,
		const FKawaiiPhysicsModifyBone& ParentBone);

	/**
	 * 親ボーンのローカル軸ごとの角度制限に合わせてボーン位置を補正する。
	 * Adjusts the bone position based on the per-axis angle limit of the parent bone's local axes.
	 *
	 * @param Bone The bone to adjust.
	 * @param ParentBone The parent bone.
	 */
	void AdjustByPerAxisAngleLimit(
		FKawaiiPhysicsModifyBone& Bone,
		const FKawaiiPhysicsModifyBone& ParentBone);

	/**
	 * Adjusts the bone position based on planar constraints.
	 *
	 * @param Bone The bone to adjust.
	 * @param ParentBone The parent bone.
	 */
	void AdjustByPlanarConstraint(FKawaiiPhysicsModifyBone& Bone, const FKawaiiPhysicsModifyBone& ParentBone);

	/**
	 * Adjusts the bone positions based on bone constraints.
	 */
	void AdjustByBoneConstraints();

	/**
	 * 出力補間に使うオフセットを現在の状態で初期化する。
	 * Initializes the offsets used by output interpolation from the current state.
	 */
	static void ResetSubstepPoseOffsets(FKawaiiPhysicsModifyBone& Bone);

	/**
	 * 固定ステップの完了時に呼び、出力補間に使う直近2ステップ分のポーズオフセットを更新する。
	 * Called after each fixed step to update the two latest pose offsets used by output interpolation.
	 */
	void CaptureSubstepPoseOffsets();

	/**
	 * 出力に使う位置を求める。固定サブステップ時は直近2ステップのオフセットを未消費時間の割合で補間し、最新ポーズへ加える。
	 * ステップが進まないフレーム（スローモーションや高fps）でも物理の見た目が滑らかに進む。シミュレーション状態は変更しない。
	 * Computes the locations used for output. With fixed substepping, the two latest pose offsets are blended by the
	 * unconsumed time and added to the latest pose, so the visible motion stays smooth on frames that run no step
	 * (slow motion or high fps). Never modifies the simulation state.
	 */
	void UpdateOutputLocations();

	/**
	 * WorldSpace のテレポート時にチェーンの現在位置と出力補間状態を移す。
	 * Moves the current chain and output interpolation state on a WorldSpace teleport.
	 */
	void ApplyWorldSpaceTeleport(const FTransform& ComponentTransform);

	/**
	 * フレームをまたぐボーン状態に NaN / Inf が入っていたら、全ボーンを現在のポーズから再開させる。復帰したら true を返す。
	 * Restarts every bone from the current pose if the state kept across frames holds NaN or Inf. Returns true if it did.
	 */
	bool RecoverFromNonFiniteState();

	/**
	 * Applies the simulation results to the bone transforms.
	 *
	 * @param Output The pose context.
	 * @param BoneContainer The bone container.
	 * @param OutBoneTransforms An array to store the resulting bone transforms.
	 */
	void ApplySimulateResult(FComponentSpacePoseContext& Output, const FBoneContainer& BoneContainer,
	                         TArray<FBoneTransform>& OutBoneTransforms);

	/**
	 * Warms up the simulation by running it for a specified number of frames.
	 *
	 * @param Output The pose context.
	 * @param BoneContainer The bone container.
	 * @param InOutComponentTransform The component transform.
	 */
	void WarmUp(FComponentSpacePoseContext& Output, const FBoneContainer& BoneContainer,
	            FTransform& InOutComponentTransform);

	/**
	 * Gets the wind velocity for a given bone from the wind sampled in PreUpdate.
	 *
	 * @param Bone The bone to get the wind velocity for.
	 * @return The wind velocity vector.
	 */
	FVector GetWindVelocity(FComponentSpacePoseContext& Output, const FKawaiiPhysicsModifyBone& Bone) const;

	// 設定から風（WindDirectionalSource）を使うと分かるか / Whether the settings show that the wind (WindDirectionalSource) is used
	bool IsWindSampleNeededBySettings() const;
	// 評価の最後に、次の PreUpdate で使う問い合わせ位置を保存する / Stores the query positions for the next PreUpdate at the end of an evaluation
	void StoreWindSamplePositions(FComponentSpacePoseContext& Output);
private:
	// 問い合わせ時のコンポーネント変換を選ぶ / Resolve the component transform at query time
	FTransform ResolveWindSampleComponentTransform(const USkeletalMeshComponent* SkelComp) const;
	// 中心の問い合わせ位置を求める / Compute the center query position
	FVector ComputeWindSampleCenterPosition(const FTransform& ComponentToWorld) const;
	// ボーンごとの問い合わせが必要か調べる / Check whether per-bone queries are needed
	bool ShouldSampleWindPerBone() const;
	// ボーンの問い合わせ位置を求める / Compute one bone query position
	FVector ComputeWindSampleBonePosition(const FTransform& ComponentToWorld, int32 BoneIndex) const;
protected:
	// GameThread で Scene の風源に問い合わせる / Queries the Scene wind sources on the game thread
	void SampleWindOnGameThread(const UWorld* World, const USkeletalMeshComponent* SkelComp);
	void CacheWorldGravityOnGameThread(const UWorld* World);

#if ENABLE_ANIM_DEBUG
	void AnimDrawDebug(FComponentSpacePoseContext& Output);

	// Draw debug Box
	void AnimDrawDebugBox(FComponentSpacePoseContext& Output, const FVector& CenterLocationSim,
	                      const FQuat& RotationSim,
	                      const FVector& Extent, const FColor& Color, float Thickness) const;

	// Draw debug Tapered Capsule
	void AnimDrawDebugTaperedCapsule(FComponentSpacePoseContext& Output, const FVector& CenterLocationSim,
	                                 const FQuat& RotationSim, float Radius0, float Radius1, float Length,
	                                 const FColor& Color, float Thickness) const;
#endif


private:
	void SetSimpleWorldReaderKey(const FKawaiiPhysicsSimpleWorldRegistryKey& Key)
	{
		SimpleWorldReaderKey = Key;
		// 自動テスト用。GameThread からのみ呼ぶ（KeyObject をデリファレンスするため）
		SimpleWorldReaderKeyObjectName = Key.KeyObject.IsValid() ? Key.KeyObject->GetFName() : NAME_None;
		bSimpleWorldReaderMode = Key.IsValid();
		RequestSimpleWorldCollisionReinit();
	}

	bool bModifyBonesNeedsReinit = false;
	// 実行時の設定変更で、ボーン参照の初期化 / データアセット由来のコリジョンと拘束の作り直しが必要か。
	// 全ビルド構成で評価の冒頭に処理する（エディタだけの毎フレーム同期に頼らない）
	// Whether a runtime settings change needs bone references re-initialized / data-asset collisions and
	// constraints rebuilt. Handled at the start of the evaluation in every build configuration.
	bool bBoneReferencesNeedReinit = false;
	bool bLimitAssetsNeedReapply = false;
	// SyncBones の対象だけを作り直す（ModifyBones の構築時にも作られるので、そのときは不要）
	// Rebuild only the SyncBones targets (they are also built when ModifyBones are built)
	bool bSyncBonesNeedReinit = false;
	bool bPhysicsSettingsRefreshRequested = false;
	int32 LastInitializedBoneSubdivisionCount = 0;
	int32 LastInitializedBoneConstraintSubdivisionCount = 0;
	// DensifyByRadiusは配置数（生成トポロジ）を左右するため再構築判定に含める。既定値はプロパティのデフォルトに合わせる
	// DensifyByRadius affects the placed dummy count (generation topology), so it's part of the reinit check. Default matches the property.
	bool LastInitializedBoneSubdivisionDensifyByRadius = false;
	// Densify=true 時のみ、node Radius 変更でダミー数を再構築するため追跡（RadiusCurveの変更は別途再init要）
	// Tracked to rebuild the dummy count when the node Radius changes while Densify is on (RadiusCurve edits still need a separate re-init).
	float LastInitializedRadius = 0.0f;
	float LastInitializedDummyBoneLength = 0.0f;

	/**
	 * 明示的なreinit要求、または前回init以降の設定変更（subdivision数/DensifyByRadius/Radius/DummyBoneLength）で
	 * ModifyBonesの再構築が必要かを判定する。EvaluateSkeletalControl_AnyThreadの長い条件式を関数化したもの。
	 * Returns true when ModifyBones must be rebuilt due to an explicit reinit request or tracked setting changes
	 * (subdivision counts / DensifyByRadius / Radius / DummyBoneLength) since the last init.
	 */
	bool ShouldReinitModifyBones() const;

	/**
	 * 要求されたボーン参照の初期化とデータアセットの再適用を行う
	 * Applies the requested bone reference re-initialization and data asset re-application
	 */
	void ApplyPendingRuntimeReinit(const FBoneContainer& BoneContainer);

	// 最後に適用したデータアセットなど。アニメーショングラフのピンは setter を通らずに書き込むので、
	// 評価ごとに今の値と比べて変更を検出する / Values last applied. Graph pins write without going through the
	// setters, so the current values are compared with these on every evaluation to detect changes
	TWeakObjectPtr<UKawaiiPhysicsLimitsDataAsset> AppliedLimitsDataAsset;
	TWeakObjectPtr<UPhysicsAsset> AppliedPhysicsAssetForLimits;
	TWeakObjectPtr<UMirrorDataTable> AppliedMirrorDataTableForLimits;
	TWeakObjectPtr<UKawaiiPhysicsBoneConstraintsDataAsset> AppliedBoneConstraintsDataAsset;
	bool bAppliedSkipMirroredBoneWithExistingCollision = true;
	void RecordAppliedLimitAssets();
	bool HaveLimitAssetsChangedSinceApplied() const;

	// SimulationSpace conversion cache (per-evaluation)
	struct FSimulationSpaceCache
	{
		FTransform ComponentToTargetSpace = FTransform::Identity;
		FTransform TargetSpaceToComponent = FTransform::Identity;

		bool IsIdentity() const
		{
			return ComponentToTargetSpace.Equals(FTransform::Identity) &&
				TargetSpaceToComponent.Equals(FTransform::Identity);
		}
	};

	FSimulationSpaceCache BuildSimulationSpaceCache(FComponentSpacePoseContext& Output,
	                                                const EKawaiiPhysicsSimulationSpace SimulationSpaceForCache) const;

	// Select cache for a given simulation space (Evaluate cache preferred)
	FSimulationSpaceCache GetSimulationSpaceCacheFor(FComponentSpacePoseContext& Output,
	                                                 EKawaiiPhysicsSimulationSpace Space) const;

	// Convert helpers using explicit caches
	FTransform ConvertSimulationSpaceTransformCached(const FSimulationSpaceCache& CacheFrom,
	                                                 const FSimulationSpaceCache& CacheTo,
	                                                 const FTransform& InTransform) const;
	FVector ConvertSimulationSpaceVectorCached(const FSimulationSpaceCache& CacheFrom,
	                                           const FSimulationSpaceCache& CacheTo,
	                                           const FVector& InVector) const;
	FVector ConvertSimulationSpaceLocationCached(const FSimulationSpaceCache& CacheFrom,
	                                             const FSimulationSpaceCache& CacheTo,
	                                             const FVector& InLocation) const;
	FQuat ConvertSimulationSpaceRotationCached(const FSimulationSpaceCache& CacheFrom,
	                                           const FSimulationSpaceCache& CacheTo,
	                                           const FQuat& InRotation) const;

	void ConvertSimulationSpaceCached(const FSimulationSpaceCache& CacheFrom,
	                                  const FSimulationSpaceCache& CacheTo,
	                                  EKawaiiPhysicsSimulationSpace From,
	                                  EKawaiiPhysicsSimulationSpace To);

private:
	// CSV プロファイラの量の stat 用カウンタ（Evaluate 中のみ有効。CSV を記録中のときだけ数える）
	// bCsvCountersActive は Evaluate の冒頭でモジュール共通の記録中フラグから取る
#if KAWAIIPHYSICS_CSV_STATS
	bool bCsvCountersActive = false;
	int32 CsvNumSimulatedBones = 0;
	int32 CsvNumForceBones = 0;
	int32 CsvNumActiveConstraints = 0;
	int32 CsvNumSubsteps = 0;
	int32 CsvNumConstraintIterations = 0;
	int32 CsvNumCollisionShapes = 0;
	int32 CsvNumWorldCollisionSweeps = 0;
	int32 CsvNumExternalForces = 0;
#endif
	// Evaluate中のみ有効なキャッシュ（SimulationSpace<->Component）
	// AnyThread評価なので「フレーム跨ぎで使い回さない」こと
	FSimulationSpaceCache CurrentEvalSimSpaceCache;
	bool bHasCurrentEvalSimSpaceCache = false;

	// Evaluate中のみ有効なWorldSpaceキャッシュ（World<->Component）
	FSimulationSpaceCache CurrentEvalWorldSpaceCache;
	bool bHasCurrentEvalWorldSpaceCache = false;
};


