# Kawaii Physics

![UE Version](https://img.shields.io/badge/Unreal%20Engine-5.3--5.9-0e1128?logo=unrealengine&logoColor=white)
[![Docs](https://img.shields.io/badge/Docs-Portal-blue)](https://pafuhana1213.github.io/KawaiiPhysics-Portal/en/docs)
[![GitHub release (latest by tag)](https://img.shields.io/github/v/release/pafuhana1213/KawaiiPhysics)](https://github.com/pafuhana1213/KawaiiPhysics/releases)
[![Downloads](https://img.shields.io/github/downloads/pafuhana1213/KawaiiPhysics/total)](https://github.com/pafuhana1213/KawaiiPhysics/releases)
[![Discussions](https://img.shields.io/github/discussions/pafuhana1213/KawaiiPhysics?logo=github)](https://github.com/pafuhana1213/KawaiiPhysics/discussions)
[![GitHub contributors](https://img.shields.io/github/contributors/pafuhana1213/KawaiiPhysics?logo=github)](https://github.com/pafuhana1213/KawaiiPhysics/graphs/contributors)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)
[![Ask DeepWiki](https://deepwiki.com/badge.svg)](https://deepwiki.com/pafuhana1213/KawaiiPhysics)
[![X (formerly Twitter) Follow](https://img.shields.io/twitter/follow/pafuhana1213?style=social)](https://twitter.com/pafuhana1213)

---

> [!TIP]
> **日本語の説明はこちら → [README_ja.md（日本語版 README）](README_ja.md)**

Kawaii Physics is a simple pseudo-physics plugin for Unreal Engine.  
It allows you to easily and cutely animate things that sway, such as hair, skirts, and breasts.

<a href="https://youtu.be/0f-l-SP07Mo">
  <img src="https://github.com/user-attachments/assets/0bc33f5c-c7db-49b3-8e98-75dc062a4e2a" alt="Demo Video" width="640px">
</a>

[Demo Video](https://youtu.be/0f-l-SP07Mo)

<details>
<summary>Contents</summary>

- [Gallery](#gallery)
- [Features](#features)
- [Getting Started](#getting-started)
- [Documentation & Community](#documentation--community)
- [Tutorials & Articles](#tutorials--articles)
- [Sample](#sample)
- [Showcase](#showcase)
- [Related Tools](#related-tools)
- [License](#license)
- [Author](#author)
- [Changelog](#changelog)

</details>

## Gallery

<img src="https://github.com/user-attachments/assets/fda69859-b60f-4fde-a683-62da3e2839e4" alt="compare" width="640px">

*Character: Gray-chan (rarihoma)*

<img src="https://github.com/user-attachments/assets/28d72d0c-4423-41c7-bc52-c5c7c3886e02" alt="dance5" width="640px">

*Character: [Original 3D Model "Lzebul"](https://booth.pm/ja/items/4887691) / Motion: [Mirai Komachi](https://www.miraikomachi.com/download/)*

<img src="https://github.com/user-attachments/assets/63faed3c-8aaa-4d4d-ae33-e98f9c8c15fd" alt="danceKano" width="640px">

*Character: [TA-style Kano Saginomiya](https://uzurig.com/ja/uzurig2-rigging-plugin-for-maya-jp/) / Motion: [Shikanokonokonokoshitantan](https://booth.pm/ja/items/5975857) / Setup: [TA Co., Ltd.](https://xta.co.jp/)*

## Features

<table>
  <tr>
    <td><img src="https://github.com/pafuhana1213/Screenshot/blob/master/KawaiiPhysics2.jpg?raw=true" width="320"></td>
    <td><img src="https://github.com/pafuhana1213/Screenshot/blob/master/KawaiiPhysics4.gif?raw=true" width="320"></td>
  </tr>
</table>

### Core & Performance

- Drop a single `KawaiiPhysics` node into your AnimGraph to drive sway bones from animation and character movement
- Uses a lightweight, PhysX-free algorithm that preserves bone lengths, so bones won't stretch or collapse even if the simulation breaks down
- Limit bending with a cone, or per local axis of the parent bone (`Per Axis`) for hinges and one-way bends

### Collision & Anti-Penetration

- Supports sphere, capsule, tapered capsule, box, and plane collisions editable directly in the viewport
- Prevent skirts and cloth from clipping through the body with `BoneConstraint` and `SyncBone`
- Collide with level geometry without per-bone traces via `Simple World Collision`

### Forces & Runtime Control

- Combine gravity and wind with custom external forces and time-varying `Procedural Wind`
- Control parameters, external forces, temporary settings multipliers, and per-node speed (`TimeScale`) at runtime from Blueprint, C++, AnimNotify, or Sequencer

### Workflow & Reuse

- Reuse parameters and collision limits via `DataAsset`, `PhysicsAsset`, and tag-based presets
- Share collision limits and wind across nodes and components (`Shared Publisher`, Experimental)

See the [Official Documentation](https://pafuhana1213.github.io/KawaiiPhysics-Portal/en/docs) and [Changelog](https://pafuhana1213.github.io/KawaiiPhysics-Portal/en/docs/changelog) for full details on each feature.

### Reference Material

The physics algorithm was inspired by:
- [Next Idolmaster Graphics & Animation Programming Preview](https://cedil.cesa.or.jp/cedil_sessions/view/416)

## Getting Started

### 1. Download

If you don't have a C++ build environment, download a prebuilt release from one of the following:

- **[GitHub Releases](https://github.com/pafuhana1213/KawaiiPhysics/releases/)**
- **[FAB](https://www.fab.com/ja/listings/f870c07e-0a02-4a78-a888-e52a22794572)** (same content as GitHub)
- **[Booth](https://pafuhana1213.booth.pm/items/5943534)** (follow the store for update notifications)

### 2. Supported Versions

- **Unreal Engine 5.3 ~ 5.9**
- UE 4.27: [v1.11.1](https://github.com/pafuhana1213/KawaiiPhysics/releases/tag/20230830-v1.11.1)

### 3. Setup & Usage

Copy the `KawaiiPhysics` folder into your project's `Plugins` folder, then add a `KawaiiPhysics` node in your Animation Blueprint's AnimGraph.

- [Installation Guide](https://pafuhana1213.github.io/KawaiiPhysics-Portal/en/docs/getting-started/installation)
- [Quick Start](https://pafuhana1213.github.io/KawaiiPhysics-Portal/en/docs/getting-started/quick-start)
- [Parameter Reference](https://pafuhana1213.github.io/KawaiiPhysics-Portal/en/docs/parameters/physics)

> [!NOTE]
> Packaging a Blueprint-only project may fail with an error. If this happens, convert it to a C++ project or refer to [this article](https://papersloth.hatenablog.com/entry/2024/02/14/201629) (Japanese).

## Documentation & Community

- **[Portal](https://pafuhana1213.github.io/KawaiiPhysics-Portal/en/docs)**: Official documentation (latest)
- **[Wiki](https://github.com/pafuhana1213/KawaiiPhysics/wiki)**: Legacy documentation (latest info has moved to the Portal)
- **[DeepWiki](https://deepwiki.com/pafuhana1213/KawaiiPhysics)**: AI-generated documentation
- **[Discussions](https://github.com/pafuhana1213/KawaiiPhysics/discussions)**: Questions, feature requests, and general chat
- **[Issues](https://github.com/pafuhana1213/KawaiiPhysics/issues)**: Bug reports

## Tutorials & Articles

### Official

- [Internal Implementation Explanation of the Self-Made AnimNode "Kawaii Physics" Part 1](http://pafuhana1213.hatenablog.com/entry/2019/07/26/171046)
- [Test of using #ControlRig to prevent skirt penetration in conjunction with #KawaiiPhysics](https://twitter.com/pafuhana1213/status/1300454762542817280)

### Unofficial (Thank you!)

- [How To Setup Kawaii Physics in Unreal Engine 5](https://dev.epicgames.com/community/learning/tutorials/d1Z9/unreal-engine-how-to-setup-kawaii-physics-in-unreal)
- [The Hidden Physics “Engine” Behind Unreal's Most Stylish Games ...](https://www.youtube.com/watch?v=9ThmoMHnHhw)
- In Japanese:
  - [A Complete Beginner's Guide to Increasing a Female Character's Kawaii with KawaiiPhysics](https://qiita.com/YuukiOgino/items/7f3198a90dab43019f26)
  - [Swaying Objects and Control Rig: A Case Study in Virtual Live Using UE](https://www.docswell.com/s/indieusgames/K4Q2XJ-2024-06-14-175045)
  - [【UE】Swaying Object Settings (Kawaii Physics)](https://techblog.sumelagi.co.jp/unrealengine/147/)
  - [【UE4】Kawaii Physics Tutorial #1](https://www.youtube.com/watch?v=hlgXuVML_is)
  - [Learn Kawaii Physics in 5 minutes!【UE5】【tutorial】](https://www.youtube.com/watch?v=TliP9vSxm4c)

## Sample

<table>
  <tr>
    <td align="center">
      <a href="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/damping.mp4">
        <img src="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/damping.jpg" alt="Damping" width="400">
      </a><br>
      <a href="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/damping.mp4">▶ Damping (02_PhysicsSettings)</a>
    </td>
    <td align="center">
      <a href="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/simple-world-collision.mp4">
        <img src="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/simple-world-collision.jpg" alt="Simple World Collision" width="400">
      </a><br>
      <a href="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/simple-world-collision.mp4">▶ Simple World Collision (03_Collision)</a>
    </td>
  </tr>
  <tr>
    <td align="center">
      <a href="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/procedural-wind-components.mp4">
        <img src="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/procedural-wind-components.jpg" alt="Procedural Wind" width="400">
      </a><br>
      <a href="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/procedural-wind-components.mp4">▶ Procedural Wind (04_Forces)</a>
    </td>
    <td align="center">
      <a href="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/sync-bone.mp4">
        <img src="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/sync-bone.jpg" alt="SyncBone" width="400">
      </a><br>
      <a href="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/sync-bone.mp4">▶ SyncBone (05_Advanced)</a>
    </td>
  </tr>
</table>

*Click any thumbnail to play the video.*

This repository includes a sample project (**UE 5.8**) with feature-by-feature examples (`L_KPS_AllExamples` and `Examples/`) and full character setups. For how to open the project, the full list of sample levels, and PIE controls, see the documentation:

- [Sample Project Guide](https://pafuhana1213.github.io/KawaiiPhysics-Portal/en/docs/getting-started/sample-project)
- [Feature Samples & Controls](https://pafuhana1213.github.io/KawaiiPhysics-Portal/en/docs/getting-started/feature-samples)

### Sample Characters

- **Gray-chan** (rarihoma)
- **TA-style Kano Saginomiya**: Provided by [TA Co., Ltd.](https://xta.co.jp/)
  - Copyright (c) 2025 TA Co., Ltd. All rights reserved
  - Terms of Use: https://uzurig.com/ja/terms_of_use_jp/

### MCP (Experimental)

The sample project enables UE 5.8's experimental **Unreal MCP** plugin so MCP clients can operate the editor. Kawaii Physics bundles a dedicated toolset (`KawaiiPhysicsToolset`) and an Agent Skill (`KawaiiPhysicsSetupSkill`) for authoring, auditing, PIE verification, and skirt tuning.

For setup instructions and available tools, see the [MCP documentation (KawaiiPhysics Portal)](https://pafuhana1213.github.io/KawaiiPhysics-Portal/en/docs/api/mcp).

## Showcase

Kawaii Physics is used in many projects!

- **[Showcase List](https://pafuhana1213.github.io/KawaiiPhysics-Portal/en/adoption)**
- Please share your work with us [here](https://github.com/pafuhana1213/KawaiiPhysics/discussions/65)!
- When sharing your work on X (Twitter), feel free to use the hashtag **[#KawaiiPhysics](https://twitter.com/search?q=%23kawaiiphysics&src=typed_query&f=live)**!

## Related Tools

- [A tool to convert VRM SpringBone to KawaiiPhysics](https://yumetengu.booth.pm/items/7943387)

## License

[MIT License](https://github.com/pafuhana1213/KawaiiPhysics/blob/master/LICENSE)

## Author

[Okazu @pafuhana1213](https://twitter.com/pafuhana1213)

## Changelog

- [Announcements](https://github.com/pafuhana1213/KawaiiPhysics/discussions/categories/announcements-%E3%82%A2%E3%83%8A%E3%82%A6%E3%83%B3%E3%82%B9)
- [Changelog (KawaiiPhysics Portal)](https://pafuhana1213.github.io/KawaiiPhysics-Portal/en/docs/changelog)

---

## Support Me If You’d Like!

If this plugin has been even a little helpful for your UE projects, I’m truly glad to hear that!

I’ve been developing it solo as both a hobby and a practical tool — squeezing out development time and even covering coffee costs out of my own pocket ☕  
If you think “Hey, this is pretty good!”, your support via a purchase on FAB or through GitHub Sponsors would mean a lot to me and help keep development going.  
(You can read more about the background behind the FAB launch [here](https://github.com/pafuhana1213/KawaiiPhysics/discussions/170).)

[💖 **Buy on FAB**](https://www.fab.com/ja/listings/f870c07e-0a02-4a78-a888-e52a22794572)  
[💖 **Support via GitHub Sponsors**](https://github.com/sponsors/pafuhana1213)
