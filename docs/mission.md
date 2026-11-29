# Diffractor's Mission

This document owns why Diffractor exists: whom it serves, the experience it promises them, the principles that
decide what it will and will not become, and the direction that follows from them. [Design](design.md) owns how it
behaves, the subject documents in [AGENTS.md](../AGENTS.md#information-ownership) own their details, and GitHub
issues own the work.

## 1. The mission

**Diffractor is the fastest way to organize photos and videos on your PC.**

Organizing is the means. The end is the moment someone sees a face again, hears a voice in an old video, or turns
to the person beside them and asks "do you remember this?". Diffractor exists so people can enjoy a lifetime of
their own photos, videos and music - reliving, showing, watching, listening and rediscovering - on a big screen, at
once, from storage they own. Everything else it does serves that moment: organizing finds it and gives it its
context, the files keep it for decades, speed keeps it from waiting, privacy keeps it theirs, and an AI agent can
take on the chores so that more of the time goes on looking.

The site, the Store listing and release notes say it in this order, speed first:

- The fastest way to organize photos and videos on your PC.
- Everything opens and plays at once.
- Your people, places and years on the big screen, a key away.
- Your photos stay in your folders, in files any program can read.
- Private by design: no account, no cloud, and AI that runs on your PC.
- Works with your AI agent, and nothing changes until you say so.

## 2. What a collection is for

People keep photos, videos and music to live with them again. What research has found about that is what
Diffractor has to do:

| Finding | What it asks of Diffractor |
|---|---|
| Recalling good memories, with or without photos to hand, raised how often people felt happy over the following week ([Bryant et al. 2005](https://link.springer.com/article/10.1007/s10902-005-3889-4)). Nostalgia builds connection to others, continuity with one's past, and meaning ([Van Tilburg et al. 2019](https://www.southampton.ac.uk/~crsi/Van%20Tilburg,%20Sedikides,%20Wildschut,%20&%20Vingerhoets,%202019,%20EJSP.pdf)) | The time spent reliving is the value, so it comes first |
| Families named sharing photos in person the most common and enjoyable thing they do with them, and the conversation mattered more than the pictures ([Frohlich et al. 2002](https://www.academia.edu/1455833/Requirements_for_photoware)) | Made to be shown: a big screen, paced by whoever tells the story, ready for its tangents |
| People reminisce most about people - more than about things, places or experiences ([Pensieve, CHI 2010](https://www.cs.cornell.edu/~danco/research/papers/peesapati-pensieve-chi2010.pdf)) | Who is in a picture is the first way in, and a person over the years the first story |
| 85% of those sent reminders to reminisce kept them coming, and said their mood was better for it (Pensieve); but memories pushed unasked can wound ([Meyer 2014](https://meyerweb.com/eric/thoughts/2014/12/24/inadvertent-algorithmic-cruelty/)), and 47% avoid photos from some period of their lives ([Popsa 2026](https://popsa.com/perspectives/memory-economy-2026-photo-trends-report/)) | Rediscovery offered, never pushed, with the people and periods someone would rather not meet kept out of it |
| 70% of phone photos are never looked at again (Popsa 2026), and parents could not find 39% of the photos of important family events they looked for ([Whittaker et al. 2010](https://link.springer.com/article/10.1007/s00779-009-0218-7)) | Organizing is how pictures come back to life: context to find them by, ways in to start from, clutter out of the way |
| Talking memories through with children helps them build a coherent sense of themselves and of others ([Fivush 2007](https://link.springer.com/article/10.1007/s10615-006-0065-1)); reminiscence brings people with dementia small but real benefits ([Cochrane 2018](https://www.cochrane.org/evidence/CD001120_reminiscence-therapy-dementia)) | Usable by every generation: big pictures, simple keys, captions that can be read from the sofa |

Popsa makes photo books, and its figures come from its own survey of 8,000 people; the others are peer-reviewed.

## 3. What spoils it

- **Waiting.** A spinner where a picture should be. The wish to look lasts seconds.
- **Clutter.** The good pictures buried under ten frames of the same burst, three copies of each, screenshots,
  receipts and memes.
- **Lost context.** No date on a scan, the wrong date on a messaging app's copy, no place, nobody named - so
  nothing can be found, and no story told.
- **Unfaithful pictures.** Colours clipped, HDR flattened, a video stretched or turned, a cloud's compressed copy in
  place of the original.
- **Scattered media.** Photos in one app, home video in another, music in a third, spread across phones, drives,
  clouds and a NAS.
- **Things in the way.** Toolbars, prompts, badges and upsells between the person and the picture.
- **Feeds that choose.** Somebody else's algorithm deciding what to show, and when - including what hurts.
- **Fear.** Of losing everything, of an edit that cannot be undone, of a company studying the family's faces.
- **Software that goes.** Picasa was retired in 2016, and Windows Photos dropped face grouping and tag search
  ([Microsoft](https://support.microsoft.com/en-us/windows/apps/photos/changes-in-the-new-photos-app)); a catalog or
  a cloud can take years of work with it.

## 4. The moments that matter

1. **A quiet evening alone.** A name or a year typed, then wandering: from a picture to the rest of its day, to the
   trip, to the same people ten years on.
2. **The family on the sofa.** The TV shows only the picture while the PC steers; the teller jumps when the story
   jumps, and a caption appears when someone asks who that was.
3. **A birthday, a wedding, a funeral.** A life's pictures of one person gathered, put in order and played as a
   slideshow or a movie with music - in an evening, not a week.
4. **Rediscovery.** This day in other years, a trip from long ago, a shuffle through the favorites - when the person
   asks for it.
5. **In the background.** A second screen or an idle TV showing favorite pictures, quietly.
6. **Films, series and music.** Picking up where it stopped, the next episode, subtitles in one's own language, a
   SID tune's three voices.
7. **Making something.** A photo brought to its best, a video trimmed to its moment, a short movie for the family.
8. **Handing it down.** Names and stories written down while someone still remembers them, in files that will
   outlast the software.

## 5. A good experience

Ten principles. Each holds wherever the collection is looked at - Items, Fullscreen, Explore, Faces, a slideshow
or a movie.

| Principle | Means | Diffractor today | Still missing |
|---|---|---|---|
| **Instant** | Opening, the next picture, zooming and playing never wait | Native decoding and drawing, thumbnails kept in the index, video previewed under the pointer | - |
| **Faithful** | Shown as it was captured | Colour profiles, orientation and aspect honoured; RAW, HEIC, JPEG XL, panoramas and 360° photos; video with its subtitles | HDR and wide-gamut colour are shown in SDR and sRGB even on screens that can show more ([rendering](rendering.md#hdr-stills)); a motion photo's moment is not played |
| **Immersive** | The window steps back | Fullscreen, whose panels and pointer leave a picture or a playing video alone after a few idle seconds; no advertising or notifications | - |
| **Connected** | Every picture leads on to its day, its trip, its people and its place | [Related items](design.md#related-items), faces, places from GPS, [Explore](design.md#explore)'s globe and timeline | One place across the years |
| **Uncluttered** | The good pictures are not buried | Ratings, labels, filters, graded duplicates | Copies and bursts collapsing to one while looking; screenshots and documents stepping aside |
| **Many ways in** | Nobody faces 100,000 thumbnails with nowhere to start | Search, the calendar, Explore, Faces, `@inprogress` for what was being watched | This day in other years |
| **Together** | Made to be shown | Fullscreen, Slideshow, shuffle, media keys | A TV or second screen showing only the picture while the PC steers; music under a slideshow |
| **Gentle** | Nothing pushed, and what hurts kept away on request | Nothing is pushed | People, periods and folders kept out of rediscovery and the background |
| **For everyone** | Grandparents and children look without being taught | Large type, the keyboard throughout, media keys, fourteen languages | A touch-friendly mode ([#38](https://github.com/ZacWalk/diffractor/issues/38)) |
| **Lasting** | What people add outlives the software | Names, places, dates and captions written into the files | The story in the teller's own voice; a copy to hand down |

## 6. Organizing serves the experience

Every chore pays out in a moment of looking:

| Chore | What it gives |
|---|---|
| Dates set right | The timeline, this day in other years, a story in the right order |
| Places | The globe, [trips](locations.md#trips-and-a-years-places), one place across the years |
| Names | A person through the years - what people reminisce about most |
| Ratings and favorites | A best-of worth watching, and what the background shows |
| Copies and bursts set aside | A slideshow without ten of the same |
| Captions | The story on screen tonight, and in thirty years |
| Backups and sync | The calm of knowing it is safe |

People look at their collection all the time and organize it in bursts: after a trip, at the year's end, before a
wedding, birthday or funeral, when storage fills, on a new PC, or when a service changes its terms. Diffractor has
to be a pleasure every day and at its best in those bursts, and every chore an agent takes is time given back to
looking.

## 7. Agents: stagehands, not the audience

An agent can find, sort, fix and draft. It cannot remember, enjoy or tell the story; those are the person's, and
they are why the collection exists. So an agent works for the experience in two ways:

- **Before, preparing an occasion.** "Get Christmas 2019 ready to show Grandma" becomes the photos and videos found,
  copies and bursts set aside, missing dates, places and names proposed, captions drafted, and a running order laid
  out as a slideshow or a `.dfv` movie ([movie](movie.md#6-project-files)) - all checked by the person before the
  evening.
- **During, as a remote that understands.** "The beach from that trip", "the video where Ava first walks", "back to
  the one with the dog" - spoken or typed, and shown in the person's window, on the big screen.

| | Is good at |
|---|---|
| A person | Looking, remembering and enjoying; taste - which shot; meaning - who and what mattered; consent - what to show, change or delete; memories the files do not hold |
| An agent | Labour at scale, consistency, cross-referencing, first drafts, and reports of what is missing |
| Diffractor | Seeing - every format, faces, places, copies; speed; and changing files safely, with staging, sidecars, rollback and a result for every item |

The contract between them:

1. The agent sees through Diffractor: the index, the search language and the evidence grades a person sees.
2. Reading is free; changing needs a grant ([tiers](agents.md#2-what-a-session-may-do)).
3. Large changes are reviewed: the agent prepares, the person checks on the big screen, and the run reports each
   item.
4. Nothing is deleted, chosen as the keeper, shown unasked or published on the person's behalf.
5. What an agent did stays in sight: [Recent changes](design.md#recent-changes), each run's results, the log.
6. The person chooses the agent, cloud or local, and the tiers say what it may see.

What the mixture still lacks:

- **One window for both.** An agent session refuses its window while the person's own Diffractor has the same
  profile open, and its own window is out of sight by default, so what an agent finds reaches the person as a list
  of paths rather than as pictures on their screen.
- **Delete is a write like any other.** A session granted `write` can run Delete and answer its confirmation
  ([app_mcp_ui.cpp](../src/app_mcp_ui.cpp)'s `rule_of`), so deletion is not yet reserved to the person.
- **Proposals as files.** A `.dfv` movie is a plain-text plan an agent writes and a person opens, checks and
  renders. Tags, ratings, captions, dates, places, names, renames and moves deserve the same: a plan file that opens
  in the matching review and needs no `write` grant.
- **Eyes for the agent.** No tool returns an item's picture, so an agent that would caption or judge one must
  screenshot the window.
- **A small tool set.** About thirty tools, many of them driving the window, crowd a small local model's context;
  task-level tools and ready-made recipes would let one do real work.

## 8. Who it is for

| Person | Enjoys | Needs | Comes looking because |
|---|---|---|---|
| Family storyteller | Showing the family its own story: the children growing up, the people who have gone | Names, dates and places right; a big screen; a copy to hand down | Picasa was retired, Windows Photos dropped faces and tags, and cloud storage keeps costing |
| Enthusiast | Their best work as it was shot | Fidelity, fast culling and comparison, metadata other tools read | Subscriptions, catalogs and slow browsing |
| Household with a NAS | Evenings on the TV with years of family photos and video | A viewer and player over the NAS's folders, and sync it can review | Phone and web galleries are poor on a TV and at work in bulk |
| Cloud leaver | Their memories back, whole | Dates, places, captions and people back in the files, and no duplicates | A price, a locked account, AI terms, or principle |
| Collector | Films, series, music, Commodore 64 tunes and games | Everything playing in one place | A drawer of single-purpose players |
| Agent user | More time looking, less time sorting | Chores delegated, results reviewed, answers shown on their screen | Cloud agents read the whole library, and there is no local one to point an agent at |

Diffractor is not for a phone-only library happily kept in a cloud gallery, a studio needing a shared multi-user
catalog, or RAW development, which it hands to the editor its user prefers.

## 9. Why now

The big photo services decide more and more of what people see, and now run agents over the libraries they hold.
Since September 2026 Google's Gemini Spark curates, edits, shares and runs scheduled automations over a Google
Photos library for paying AI subscribers
([TechCrunch](https://techcrunch.com/2026/09/04/googles-gemini-spark-can-now-manage-your-google-photos-library/)),
beside the Memories feed that already chooses what to show. Microsoft Photos searches local pictures by
description only on Copilot+ PCs
([release notes](https://learn.microsoft.com/en-us/windows-insider/release-notes/apps/photos)). Lightroom's catalog
comes with a subscription, $19.99 a month for new subscribers since Adobe closed its cheaper plan in January 2025
([comparison](https://www.photographytalk.com/lightroom-alternatives-2026/)), and Google Takeout returns photos with
their dates, places and captions split off into JSON files beside them
([explainer](https://www.foliosort.app/google-photos/takeout-json-files)).

Meanwhile more people keep their own. In a 2025 survey 60% had run out of cloud space in the previous six months
and 35% found it ever more expensive, while 45% used an external drive and 19% a NAS
([Western Digital](https://www.westerndigital.com/en-au/company/newsroom/press-releases/2025/2025-03-25-western-digital-world-backup-day)).
Immich, a self-hosted Google Photos, has passed 100,000 GitHub stars since its stable release in October 2025
([review](https://www.gappsy.com/tools/immich/)). Models that call tools run at home: LM Studio hosts MCP servers
and a 20-billion-parameter model fits in 16 GB ([guide](https://localaimaster.com/blog/lm-studio-mcp-setup)), and
llama.cpp's own interface hosts them too ([setup](https://vdf.ai/blog/mcp-ollama-lm-studio-setup/)).

Four shifts give Diffractor its place:

1. **What is left is the looking.** An agent can find, sort and fix; it cannot remember a face, laugh at a video or
   choose the picture for a funeral. As agents take the chores, what remains is what people kept the collection
   for, and it happens on a screen in front of them.
2. **Agents favor open collections.** An agent works best on plain folders, standard metadata and plain-text
   plans, which is how Diffractor has always kept a collection. A catalog only its vendor's agent can work is the
   new lock-in; files any agent can read are the way out.
3. **Review becomes the bottleneck.** An agent can propose five thousand changes in a minute. What is scarce is a
   person's attention to check them, and checking pictures is big-screen work - thumbnails at speed, side by side,
   in context. Diffractor's analyze, review and run grammar ([guided operations](design.md#guided-operations)) is
   that review already.
4. **AI no longer needs the cloud.** Face search runs on the CPU inside Diffractor today, and a local model can
   drive Diffractor. A collection can have AI help without leaving the house.

The cloud services offer a feed to look at the library they hold and an agent to run it. **Diffractor is where you
enjoy the library you hold, with the agent you choose keeping it in order.**

## 10. The promise

Five commitments, the first above the rest. Every feature serves at least one and breaks none.

### 10.1 The experience comes first

A collection is kept to be looked at, played and shown, and every view is judged by the principles of
[§5](#5-a-good-experience). **Never:** a view that waits on an agent, a window given over to a chat, or a feed that
chooses what the person sees.

### 10.2 Your collection, where it already is

A [collection](collections.md) is a short declaration of folders, not an accumulation: the file system stays the
organizing tool, nothing is imported into a catalog, there is no library file, and a detached drive or NAS stays
known by its label. **Never:** a proprietary library, an "add to library" step, or copies of the user's files in
Diffractor's own storage.

### 10.3 Your files and your privacy

The tags, ratings, captions, places, dates and names a user gives are written into the files or their sidecars,
in XMP, EXIF, IPTC and ID3 ([metadata](metadata.md)); the index is a rebuildable cache, and the one store of
Diffractor's own, the face book, exports to a file. Diffractor reads the tags and face names Lightroom, digiKam,
Picasa and Windows wrote into the files, so arriving from them costs nothing, and leaving costs nothing either.
Nothing leaves the PC unless the user turns it on: place names come from a gazetteer Diffractor carries
([locations](locations.md#place-data)), face search uses no network ([faces](faces.md#11-privacy-and-recovery)),
and each network use - updates, reports, dictionaries, map tiles - is disclosed and switched separately
([implementation](implementation.md#persistence-and-network)). **Never:** an account, a required cloud,
diagnostics carrying an identity or file information, or a description of the user's media that only Diffractor
can read.

The same truth is told about agents: an agent sees what its tiers allow, a cloud model's provider sees what the
agent sees, and a local model keeps everything on the PC.

### 10.4 Fast, lean and native

Diffractor starts and responds quickly at any collection size, is one program carrying everything it needs, and
runs on the PC people already have, its installer edition reaching back to Windows 7 and 32-bit PCs. Speed is a
product requirement, not a feature ([design drivers](design.md#primary-design-drivers)). **Never:** a feature that
slows starting, opening, playing, browsing or searching, or a runtime, service or GPU the user must install.

### 10.5 Agents decided by people

The MCP server is built in ([agents](agents.md)). An agent uses the search, commands and reviews a person uses;
reading is the default, and changing needs a grant in the agent's configuration, which is the user's. An agent's
answer is often a view rather than a change, shown where the person is looking. Plans are reviewed before they run,
and deleting - and so choosing which copy to keep - is the person's alone. **Never:** autonomous deletion, keeper
choice or bulk resolution of duplicates ([collections](collections.md#74-what-redundancy-reporting-will-not-do)).

## 11. C++ as an advantage

Native code is how the experience is kept, and AI makes it matter more, not less:

1. **Latency is feeling.** A picture that opens at once, a video that starts at once and thumbnails that keep up
   with the scroll are most of what makes looking a pleasure. The same speed keeps review honest: slow review
   becomes rubber-stamping.
2. **Fidelity needs the whole pipeline.** Diffractor owns its decoders (libfiles, and FFmpeg built from source),
   its colour mapping and its renderer (libdesktop's Direct3D 11 and software backends), so showing HDR and wide
   gamut on screens that can is its own work to do, not a wait on a platform framework.
3. **Small enough for the PC by the TV.** One executable under 70 MB - 53 MB for 32-bit - carries FFmpeg and the
   photo decoders, SQLite, the face networks and a Commodore 64, with its place names and translations as text
   files beside it. There is no runtime, service, container or database server, so an old laptop or a small PC
   beside the TV runs it, which matters to the many left behind by Windows 10's end.
4. **AI without a runtime.** [libmug](https://github.com/ZacWalk/libmug) runs face detection and recognition on
   the CPU in its own SIMD kernels, with weights pinned and quantized at build time: no Python, no ONNX Runtime, no
   GPU or NPU. The same route can bring search by what a picture shows to every PC, not only Copilot+ PCs.
5. **The agent is the app.** The MCP server is the program itself, so an agent passes through the same targets,
   availability rules and previews as the window, and its answers come straight from the loaded index - cheap
   enough for a small local model to call often.
6. **Headless, deterministic and owned.** The software renderer draws, captures and records a window nobody sees,
   so agents, tests and tutorial videos run unattended. libdesktop, libfiles, lib64 and libmug are Diffractor's
   own, so no platform framework's churn can take features away, and Linux is a port rather than a rewrite. The
   line has run since ImageWalker in 2000.

The price is memory safety. Media from anywhere is hostile input, and agents will bring more of it. A warning-free
build, static analysis, crash-loop protection and the test suite are the floor; fuzzing the decoders and metadata
readers, and sanitizer builds, are the next step. Coding agents have narrowed C++'s old cost of development, and
the routing documents, the headless gate and the [sweep](testing.md#the-sweep) are what let them work here safely.

## 12. Keeping faith with existing users

The people already using Diffractor chose it for speed, for files that stay theirs, and for asking nothing of
them. Growth must not cost them that:

1. **Free stays free.** No account, advertising or subscription, and nothing free today goes behind a payment.
2. **Nothing new is on uninvited.** AI features are opt-in, local, bounded and pausable, as face search is, and
   named by what they do rather than as AI. Agent support stays invisible until an agent is connected.
3. **Speed is a release gate.** No release makes starting, opening, playing, browsing or searching slower on the
   same collection.
4. **Habits stay.** Keys, defaults and workflows stay; a change of behavior arrives as an option whose default is
   today's, as the plan for [#269](https://github.com/ZacWalk/diffractor/issues/269) does.
5. **Both editions, and old PCs, stay welcome.** The Store and installer editions both continue; the installer
   keeps 32-bit and Windows 7 for as long as the toolchain allows, and the end is announced, not discovered.
6. **Few new words.** Every visible string costs thirteen volunteer translators; agent-facing text is English and
   costs them nothing.
7. **Safety and viewing before novelty.** Data-safety bugs, and bugs in how pictures and video show, close before
   new surface ships.
8. **The delights stay.** SID tunes, tracker modules and the Commodore 64 are part of the craft people come for.

## 13. What Diffractor will not become

- A cloud, an account or a subscription.
- A feed: it shows what the person asks to see, and never decides that for them.
- A phone app or phone backup service: it imports from phones, and works alongside Immich, Syncthing or the phone's
  own backup.
- A RAW developer or layered editor: it opens files in darktable, Affinity, Lightroom or whatever the user prefers.
- A generator: edits correct a picture and never invent what was not there.
- An autonomous organizer: no unattended deletion, keeper choice or bulk resolution.
- A multi-user catalog for a team.
- A chatbot, or a back end for agents: agents connect from outside, and the window stays the person's.

## 14. Direction

Every release keeps looking instant and faithful, and fixes how pictures and video show before it adds surface.
Beyond that, in order, each step keeping every promise above. A step becomes GitHub issues when it is taken up and
leaves this list once it ships; this section states intent, not status.

### 14.1 First: the experience

1. **The big screen.** A TV or second monitor shows only the picture, the slideshow or the movie while the PC
   steers, and an idle one can show favorites in the background
   ([#94](https://github.com/ZacWalk/diffractor/issues/94)).
2. **Faithful on modern screens.** HDR photos and video, and wide-gamut colour, shown as such on displays that can
   show them, as edits already keep them; a motion photo's moment played from its still.
3. **Play anything.** Any search, trip, person, year or day played as a slideshow, with music under it and its pace
   chosen; and playback that keeps up - a few seconds back or on
   ([#31](https://github.com/ZacWalk/diffractor/issues/31)), and playing on while browsing
   ([#73](https://github.com/ZacWalk/diffractor/issues/73)).
4. **Out of the way.** Copies and bursts collapse to one while looking, and screenshots and documents step aside -
   a way of viewing, with nothing deleted.
5. **Rediscovery, gently.** This day in other years, a trip from long ago, a person then and now, one place across
   the years - opened by the person, with the people, periods and folders they choose kept out of it.
6. **The listing people asked for.** Names under thumbnails
   ([#223](https://github.com/ZacWalk/diffractor/issues/223)), a compact view
   ([#112](https://github.com/ZacWalk/diffractor/issues/112)), custom shortcuts
   ([#237](https://github.com/ZacWalk/diffractor/issues/237)), moving on after a rating
   ([#136](https://github.com/ZacWalk/diffractor/issues/136)) and a touch-friendly mode
   ([#38](https://github.com/ZacWalk/diffractor/issues/38)).

### 14.2 Next: agents as stagehands

7. **Attach to the running window.** An agent session joins the person's open Diffractor - one index, one window,
   an indicator while it works and a way to stop it - so that what it finds is shown where the person is looking,
   and a spoken or typed request can steer the big screen.
8. **Deletion stays the person's.** An agent marks what it would remove, or puts it in a plan; only the person
   deletes, from the window.
9. **Plans as files.** A plain-text change plan, written by any agent or script, opens in the matching review,
   where the person runs it or not. It needs no `write` grant and leaves a record.
10. **Pictures for agents.** A `capture` tool returns an item's picture, a video's frames, or a contact sheet of
    many items, at a size a model can afford.
11. **A lean tool set and recipes.** Task-level tools by default, the window-driving and developer's tools on
    request, and recipes offered as MCP prompts and tested end to end with a local model: get an occasion ready,
    a person through the years, the year in three minutes, show me a person, place or time, organize an import,
    place what is unplaced, check the backups.
12. **Leave the cloud cleanly.** Import reads Google Takeout's JSON sidecars and writes their dates, places,
    captions, favorites and people into the files, keeps a Live Photo's still and motion together, and skips what
    presence says is already held.

### 14.3 Then: see more

13. **Search by what a picture shows, on any PC:** compact image and text embeddings run as libmug runs faces -
    on the CPU, with permissively licensed weights pinned at build time - built in the background as face search
    is, combined with who, where and when, and "more like this" from any item.
14. **Evidence of clutter and quality** - screenshots, documents, receipts, blur, darkness, closed eyes - for
    viewing to set aside and reviews to group, never as actions.
15. **Bursts as a review:** each burst on one screen, the person picking its keepers, an agent free to rank them
    first.

### 14.4 Later: lasting and reach

16. **Stories in their own voice:** a spoken story recorded beside a picture, in a file of its own, and played as
    the picture shows.
17. **A copy to hand down:** a chosen set as plain folders, captions and a page to browse them by, readable without
    Diffractor.
18. **A portable edition** ([#13](https://github.com/ZacWalk/diffractor/issues/13)), its settings and index beside
    the program, for a collection carried on a drive.
19. **Hardening:** fuzzing and sanitizer builds for the decoders and metadata readers.
20. **A Linux edition** for people leaving Windows 10 behind, once it costs Windows nothing.

## 15. How we will know

- **Looking stays instant:** the time to the first picture, to the next, to playback, and scrolling a large
  collection - measured each release with starting and indexing - are never worse.
- **Pictures stay faithful:** colour, orientation, aspect and HDR fixtures pass on every renderer.
- **People look more than they fix:** where people allow aggregate feature counts, Fullscreen, Slideshow, Explore
  and playback grow against the tasks.
- **Reviews talk about memories:** what people write about Diffractor names their family, trips and films, not
  only its tools.
- **Trust holds:** no data-loss issue is open at release, and crash reports fall.
- **The mixture works:** the recipes complete end to end with a local model as well as a cloud one.
- **Existing users stay:** installer-edition updates keep pace, and long-time reporters keep reporting.

## Where this lives

| Promise | Owned by | Source |
|---|---|---|
| The experience | [design](design.md#selection-and-viewing), [zoom](zoom.md), [rendering](rendering.md), [locations](locations.md), [faces](faces.md) | [view_media.h](../src/view_media.h), [view_items.cpp](../src/view_items.cpp), [view_explore.cpp](../src/view_explore.cpp), [model_related.h](../src/model_related.h) |
| The collection | [collections](collections.md) | [app_settings.cpp](../src/app_settings.cpp), [model_index.cpp](../src/model_index.cpp) |
| Files and privacy | [metadata](metadata.md), [file I/O](file-io.md), [faces](faces.md#11-privacy-and-recovery), [implementation](implementation.md#persistence-and-network) | [files.cpp](../src/files.cpp), [metadata.cpp](../src/metadata.cpp) |
| Fast, lean and native | [implementation](implementation.md), [rendering](rendering.md), [third-party](third-party.md) | [model.h](../src/model.h)'s `async_strategy`, [model_faces.cpp](../src/model_faces.cpp) |
| Agents | [agents](agents.md), [movie](movie.md#6-project-files) | [app_mcp.cpp](../src/app_mcp.cpp), [app_mcp_tools.cpp](../src/app_mcp_tools.cpp), [app_mcp_ui.cpp](../src/app_mcp_ui.cpp)'s `rule_of` |
