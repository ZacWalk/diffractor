---
description: Backend parity, the animation gate and device lifetime for Diffractor's rasterisers and media layer.
applyTo: 'src/render_*.cpp, src/av_*.cpp, src/av_*.h'
---

# Rendering and media

Owning document: [rendering](../../docs/rendering.md); zoom's rendering tiers are [zoom](../../docs/zoom.md)'s. The
draw backends are libdesktop's, and a change to one is made there, under its AGENTS.md.

## Two backends, one result

libdesktop's Direct3D 11 renderer
([d3d11.cpp](https://github.com/ZacWalk/libdesktop/blob/main/src/render/win/d3d11.cpp)) and software renderer
([software_context.cpp](https://github.com/ZacWalk/libdesktop/blob/main/src/render/software_context.cpp)) must
produce the same picture from what these files hand them; a change whose result differs is incomplete until they
agree or [rendering](../../docs/rendering.md) states the difference. The software renderer replays the recorded
scene into one system-memory BGRA buffer as large as the window, a cache-sized band of rows at a time within the
damaged region; the buffer keeps its pixels between frames, and a partial repaint writes only its damage.

Software rendering is not a rare path: it draws every window after a GPU crash or device loss, and dialogs and
bubble popups in every session.

## Animation

Alpha fades are decoration, dropped when they would cost more than they convey: gate on
`render::animations_enabled()`, animate alpha only through `ui::animate_alpha`, and never bypass the gate. Under CPU
rendering every transition completes immediately - same result, sooner - and no state, target or availability may
differ between the animated and immediate presentation.

## Device lifetime

Device loss is expected, so anything cached against the device must be rebuildable. When reasoning about caching,
read `render::gpu_perf` creation totals: views, targets, textures and buffers should flatten early, and any keeping
pace with the frame count is being rebuilt per frame.

## Classification

A rendering change is almost never internal: if the pixels, the timing or a command's availability differ, it is a
[behavior change](../../AGENTS.md#behavior-changes) and its owning document must say so. "It is only the renderer"
is the most common misjudgement in this repository.

## Checks

`/test:*surface*`, `/test:*colour*`, `/test:*video*`, `/test:*audio*`, after a Debug build with
`.\dd.ps1 build debug`. The suite draws into no window, so what shows only as pixels on screen is verified by eye:
run `.\dd.ps1 cpu` as well as a normal run when a change touches both backends.
