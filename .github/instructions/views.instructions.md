---
description: UI-thread ownership, invalidation, handle safety, and naming for views and controls.
applyTo: 'src/view_*.cpp, src/view_*.h, src/ui_*.cpp, src/ui_*.h'
---

# Views, controls, and layout

Owning documents: [design](../../docs/design.md) for what the user sees,
[selection controls](../../docs/selection-controls.md) for the selection panel,
[implementation](../../docs/implementation.md#view-invalidation) for the invalidation contract.

## UI thread and ownership

Views, controls, hosts, controllers and `view_element` instances are UI-thread-owned: their mutable state is read
and written only on the UI thread. No filesystem, database, decoding, indexing, hashing, querying, thumbnail, map or
network work happens here - request it. Paint never accesses SQLite or scans files, directly or through a helper: a
paint path lacking data asks for Source work and draws what it has.

Ownership runs down the tree. `view_element_ptr`, `ui::control_ptr` and `view_controller_ptr` are `std::unique_ptr`
(single ownership); `app_frame` owns its panes and views as members, and a view owns its panel. A child refers up to
its owner by reference; what an owner holds is reached through it when needed - typed members and accessors, layout
spans (`std::span<view_element* const>`), `visit_children` and `keyboard_regions` - and not kept for later; what can
outlive what it names keeps an id (`ui::frame_id`, `ui::element_id`). No `shared_ptr`, `weak_ptr` or
`enable_shared_from_this` for a UI object. A callback queued for later or handed to a worker goes through a
`platform::ui_scope` its object owns (`_scope.guard(...)`, the scope declared last), and does nothing once the object
has gone. A gesture acting on an element names it as its target, so its host lets it go first. An event handler may
delete what it runs in - its own subtree, its dialog - which goes once the event returns.

## Hit testing

A controller's `bounds()` is its own region, never the element narrowed by what covers it, which would drop the
click and hover on the covered part. The host may cache the answer for `hit_test_context`: test every
higher-precedence region through `ctx.occluded()`, so recording it cannot be forgotten, and never restate the same
rectangles afterwards as exclusion arithmetic ([implementation](../../docs/implementation.md#hit-testing)).

## Absent handles

A `ui::frame_ptr` member that can be unset is reached **only** through its accessor, which answers `ui::no_frame()`
rather than null; callers do not test it, and a raw `_frame->` on such a member is a lint failure.

**Existence is not visibility.** Never bind a handle's lifetime to whether the thing is on screen: a hidden panel
still populates, counts, ticks and invalidates, so attach it unconditionally and gate only the repaint.

## Naming

Source uses [design](../../docs/design.md#naming-views-modes-and-presentation-choices)'s names. A **view** is one of
the named top-level presentations; the modes are zoom mode and a running Slideshow; everything else the user
chooses is a **presentation choice**. "Edit mode", "tag mode" and "items mode" name nothing. **Fullscreen** is one
word.

## Layout and relayout

Relayout from a resize, toolbar wrap or presentation change preserves orientation in each pane: the focused visible
item keeps its screen position where possible, otherwise the content nearest the viewport centre, with proportional
scroll as the last fallback.

A control the user is manipulating keeps ownership of its value across result refreshes. Refreshes it triggered
coalesce, discard superseded results, and must not recreate, reposition, or write back to the captured control.

## Testing without a window

`view_state` runs headless ([testing](../../docs/testing.md#testing-behavior-without-a-window)): `browsing_fixture`
in [test_fixtures.h](../../src/test_fixtures.h) drives it. Where a decision is trapped inside a method that also
performs it, **extract the decision** rather than building a window, as zoom, playback advance, the address-box
session and the accelerator table are.

## Checks

`/test:*layout*`, `/test:*scroll*`, `/test:*selection*`, `/test:*zoom*`, `/test:*command*`, after a Debug build
with `.\dd.ps1 build debug`.
