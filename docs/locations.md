# Diffractor Locations

This document owns place attribution, location search, distance, the maps and globes, Explore's trips, visit
derivation, and map-tile storage. [product.md](product.md) owns navigation and presentation, including
[Explore](product.md#explore)'s timeline; [Metadata](metadata.md) owns GPS tag mapping; [design.md](design.md) owns
threading and database boundaries.

## Place Data

Diffractor ships a compact GeoNames-derived gazetteer - places, regions and countries, with population, coordinates,
alternate and localized names - from which the generator removes duplicate records while keeping useful alternate
names.

Each record carries the smallest name that identifies it: the name alone when no other record shares it, the name and
country when none other in its country does, else the name, region and country. The generator works these levels out
over the records it writes, from their default names, so a place is named alike in every language. One composer,
`df_qualified_name`, writes a place's name at its level, with the country's short common name.

`df_location_cache` loads it once, on the location worker, indexing coordinates in a KD-tree and names for lookup and
autocomplete; it resolves records, finds nearby or significant places in an area, and localizes names. Every table names
a place by its 32-bit number: the KD-tree, the ids, and the n-grams, each a run in one array of places. The KD-tree
only accelerates candidates: nearest-place and attribution decisions use geodesic distance with wrapped bounds, so
seams and poles stay correct.

## Item Locations

An item may store place, state, country, coordinate, altitude and GPS date; stored text is its authored metadata.
Where text is absent and a coordinate exists, Diffractor derives a place for grouping, search and display without
writing it back. Only an explicit edit writes a location: Locate writes the reviewed coordinate alone through the
metadata pipeline, leaving place, state and country to be derived from it, and so does
[Places from nearby photos](#places-from-nearby-photos) for each group it is told to place. Browsing, indexing,
grouping and searching never modify a file.

A place labels a coordinate only within a radius that grows with its population - 10 km, or 15, 25, 50 or 100 km for
a place of at least 1,000, 10,000, 100,000 or a million people - so a photo taken far from anywhere is not confidently
mislabelled. The coordinate is *at* the nearest place whose radius reaches it; failing that, *near* the nearest place
within three of its radii; failing that, *remote*, named only by the country of the nearest place when that lies within
300 km. An item near a place or remote also gets the distance and direction, to one of eight compass points, from the
nearest place whatever its radius; one at a place needs no more than the name. Answers are remembered per cell of 0.01°,
about a kilometre, which collapses nearby coordinates without changing an answer.

### Places From Nearby Photos

Locate's panel offers Places from nearby photos for its selection. Of the selected items Locate can write, those that
say when but not where they were taken are grouped by the photo with a place taken nearest each in time, no more than
15 minutes before or after it - a photo of the collection or of the selection - in runs of items taken one after
another that share it. When an item was taken is the one date its metadata shows ([metadata](metadata.md#dates)); one
whose metadata gives no date is left out rather than placed by when its file was made. A place the review wrote itself
lends none on, so the review never carries its own suggestions further.

The review takes the place of the panel's placement and of the strip. Each group is named by its photo's place and
when that photo was taken, and shows it, marked with a pin, beside the photos that would take its place, with how many
they are and the furthest of them from it in time, in whole minutes. The map marks each group's photo and centres on a
group when its row or its marker is picked; it has no crosshair, as nothing is written at its centre, and a drag only
looks around. While the collection is still being read, the review says so rather than that there are no groups; one
with more than 250 groups lists the first 250 and says how many more there are.

Add location writes the ticked groups as one bulk change, each item given its group's coordinate alone and read again
from its file just before: an item that has a coordinate by then is skipped, and listed, rather than written over. The
review waits for the write to finish before refreshing its groups or offering Undo. If a file cannot be read or
written, Diffractor reports the failure. Undo covers only the files successfully placed. If Undo fails, you can
retry it for the remaining files. Undo takes out exactly the coordinates the change wrote -
from the packet and from the photo's own EXIF, where a place would otherwise outlast it - and skips an item whose
place has changed since. Undo is offered in the review until a later bulk change replaces it or Diffractor closes, and
Recent changes opens the review again with it ready. Back returns to placing the selection.

## Location Search

- `loc:` and `near:` resolve a place name or coordinate and may carry a radius.
- `place:`/`city:`, `state:` and `country:` constrain the location level.
- `latitude:` and `longitude:` compare stored coordinates.
- `area:` is read for saved map-cell searches; map actions produce `loc:` terms.
- `@remote`, a word without an argument, selects items whose coordinate is remote and which store no place or state.

Every location scope completes from the gazetteer, differing only in the level it constrains to, and a completion
arrives as a finished term.

Plain words also search the place, region, country and nearby city an item's GPS names, alongside filenames, other
metadata and faces. `london zac` requires **both** words on one item: a London geotag and a Zac face qualify, as do a
London caption and a Zac tag. `loc:` or `person:` restricts a word to that field.

A city search includes known subdivisions without changing the place shown on a photo. The gazetteer gives a GeoNames
populated section (`PPLX`) a parent city when one in the same country, region and second-level area lies within 50 km,
has at least 100,000 people, is larger than the section, and has at least twice the population of any rival there; a
separate nearby town gets none. For stored place names, the region and country narrow the lookup, and records that
disagree on the parent infer none. An explicit radius still measures from the requested centre.

Distance accepts metres, kilometres and miles and is normalized for display. Text matching uses gazetteer identity and
the item's stored or derived location; coordinate matching uses geodesic distance. Generations stop an older lookup
replacing a newer query's answer.

Autocomplete shows localized place and country names, each labelled at its level rather than always in full, but limits
a place prefix of one or two letters to the default location's country; country-code completion uses the code itself.

Location grouping uses the same effective place identity as location search, so a group header or a place chip
reproduces the items it counted, coordinate-only items included.

## Map And Globe

The sidebar globe shows the collection's orange heat map on an orthographic sphere. It first faces the collection's
count-weighted centre and stays wherever the user turns it; a drag turns it and never invokes a marker, and Escape
during the drag puts it back, for both globes, which share where they face. A click uses the marker under the pointer
on release, and only the near hemisphere is drawn or hit-tested. A globe button in the lower-right corner the sphere
leaves clear, its background shown only under the pointer, expands it into Explore's globe. The keyboard passes over
the sphere, whose clicks are placed as it is drawn, and reaches that button.

### Explore's Globe

[Explore](product.md#explore)'s globe is the same sphere, larger, zooming from the whole world to streets: the wheel
zooms about the pointer, the status-bar buttons about the centre, and a drag turns it keeping the grabbed point under
the pointer. It is Explore's Places lens; while the Calendar lens shows instead, the globe keeps its facing and zoom
for when Places is chosen again, and its zoom buttons wait. The two globes face wherever the user last turned either;
Explore taking up a turn made on the sidebar's shows its whole sphere.

Zoomed in, the sphere is draped with the Locate map's tiles, at the level whose pixels are nearest the screen's at each
part of it. A tile not yet arrived shows the finer tiles still held from before a zoom out, each over its quarter, and
its nearest arrived ancestor over the rest, else the built-in map, which also shows beyond the tiles' 85° of latitude,
so drawing never waits for the network. Tiles are fetched and kept as the [tile cache](#tile-cache) says; a session
that may not reach the network shows only cached ones; and the tiles' attribution shows while any are drawn.

Places gather into clusters, one per cell about 64 pixels across at the scale the globe is seen at, so zooming in
splits clusters and zooming out merges them. Cells are square on the sphere, in bands of latitude, so each covers about
the same ground anywhere, and grow with the display's scale as markers do; where a cell edge falls between places a
marker apart, the larger cluster takes in its neighbour. A marker grows with its count. Markers are orange; those
highlighted by the timeline are gold. Hovering shows the item count, capture year or year range where known,
and the search radius. Clicking a cluster opens its area, as below; a drag never does.

### Areas Become Places With A Radius

A map area resolves to a named place and a radius covering its items, or to its coordinate and that radius when
nothing near enough names it. Invoking it opens a `loc:` search, changing the query only: grouping, sorting, focus and
selection stay.

Map bubbles show the resolved name, count, and a representative image when available. Marker cells are aggregated for
the current zoom off the UI thread and published as complete snapshots that paint and hit testing share. A name may
arrive later; until then a bubble states only what is known and stays actionable through its coordinate.

Locate's fixed crosshair marks the coordinate to write. A drag pans the map, even if interrupted, and clicking a
cluster centres it. Add location writes only selected files offered by the strip. **Show items with no location**
excludes already placed files from the count and the write, even if they remain selected. A failed write stops the
batch and reports the error. Open next and Open previous move only after all targets were saved and only if the
selection is still current.

## Visits

`df_compute_visits` derives visits on the location worker from a detached snapshot of the current results. It tallies
the places of every item with a location, by text or coordinate, and builds visits from those that are also dated: it
clusters nearby items, merging clusters whose centres lie within 25 km; splits each cluster at gaps longer than three
times the median gap, held between 14 and 180 days; sets long residence-like runs apart as eras; ranks a bounded set of
candidates, keeping at most ten; and publishes only if its request is still current. Of what it derives, Items
presents only the tally, as [the places row](#the-places-row). Visits are derived, never stored as albums or written
into files.

## Trips And A Year's Places

Explore labels its timeline with trips, and each year with the places it was spent away from home. A place here is a
country, or a state with its country, matched as `country:` and `state:` match it: the file's own text, else the
gazetteer's answer for its coordinate. A city is never the place, because a place search also reaches items near it
and would list more than was counted.

Each day with located items is where most of them were taken. Home, for a year, is the country and the state most such
days fell in over that year and the years either side, and any other holding a quarter of them; a year with none
borrows the nearest year's. A day is away in a country that is not home, or in a state of home's country that is not
home's. A trip is a run of days away in one place - broken by a day anywhere else, or by more than four days with
nothing located - holding at least three items. Its count, and its search, are the items of its place taken within its
days, and playing it plays what that search lists. Trips are found over every dated item, the older years the timeline
folds among them, and are drawn with those years while they are unfolded. A person's years
([product.md](product.md#explore)) show the collection's trips that person was on, found over everyone's days as here,
each counting and opening their items of it alone; trips are never worked out again from one person's days, where home
would be wherever they were photographed most.

A year's places are those its trips went to, up to four, by the most items of the place taken that year. Each opens
that place's search together with the year, and counts what that lists; in a person's years, their items of it.

## The Places Row

For a location search or drill-down not already grouped by location, Items heads its results with a row of the
strongest effective places in them, up to eight, each chip a count that opens the level-scoped search which produced
it. The row is hidden when location group headers already say this or the results hold fewer than two places; with
more than six chips it collapses to a one-line header rather than bury the items, until expanded; and, like every
optional row ([product.md](product.md#application-structure)), it is navigation only. Partial place identities that
would overlap the same items are first merged into one non-overlapping predicate, so a chip's count and its search stay
one promise; where no common predicate covers an overlap, the largest exact predicates that do not overlap are kept and
the smaller overlapping ones left out.

## Tile Cache

Downloaded map tiles live in `map-tiles-cache.db`, beside the index database in the cache folder but apart from it, and
owned by the tile-database queue. The store is rebuildable, and pruned to tiles used within 30 days and to 256 MB by
least-recent use, while never evicting a tile fetched within the last 7 days, as the OpenStreetMap tile usage policy
asks; an unreadable store is replaced without touching media data, and if it cannot be opened maps work without
persistent caching.

Only tiles a map or globe is showing are fetched, nearest the middle of the view first. A tile the view has left is let
go wherever it waits - for the store, the network or its decode - so the tiles on screen never wait behind ones that
were, and nothing is downloaded for a view already left, as the same policy asks. Two tiles download at once, each
worker taking the most wanted tile still shown, while the map queue's other workers decode tiles the store holds. A
tile that could not be had is not asked for again for ten seconds. If a refused or discarded worker was the last one
scheduled, its waiting requests are released and use the same retry delay.

## Threading

Gazetteer loading, attribution, marker building, Explore's model and clusters, visit derivation, the groups Places from
nearby photos finds, and tile-store access stay off the UI thread and outside paint. Workers publish detached results,
which the UI applies after lifetime, query, language and generation checks; [design.md](design.md#shared-data) owns
how the tile cache and the visit timeline are shared.

## Where this lives

- [model_location.h](../src/model_location.h) and [model_location.c](../src/model_location.c): coordinates,
  effective locations, and attribution's radii (`df_location_attribution_radius_km`) and compass points.
- [model_locations.c](../src/model_locations.c) and [model_locations.h](../src/model_locations.h):
  `df_location_cache`, the gazetteer, attribution (`df_location_cache_find_attributed`), the distance and direction
  from the nearest place (`df_bearing_descriptor`), `df_qualified_name` and autocomplete.
- [model_visits.c](../src/model_visits.c) and [model_visits.h](../src/model_visits.h): `df_compute_visits`, the place
  tally, and `df_visit_place_search`, the search a place chip opens.
- [model_search.h](../src/model_search.h): location scope spellings and the level each constrains to.
- [model_search.c](../src/model_search.c): location query parsing and matching, `@remote` among it.
- [app_sidebar.h](../src/app_sidebar.h), [app_sidebar.c](../src/app_sidebar.c), [ui_globe.h](../src/ui_globe.h),
  [ui_globe.c](../src/ui_globe.c), [render_globe.c](../src/render_globe.c) and
  [render_globe.h](../src/render_globe.h): the globes, their tile draping, and the sidebar's map actions.
- [model_explore.c](../src/model_explore.c) and [model_explore.h](../src/model_explore.h): trips, a year's places,
  Explore's clusters, and a map area's name and search, which both globes share.
- [view_explore.c](../src/view_explore.c): Explore's globe, its zoom, and its links to the timeline.
- [ui_map_common.h](../src/ui_map_common.h), [ui_map_common.c](../src/ui_map_common.c) and
  [view_locate.c](../src/view_locate.c): the tile cache maps and globe share - its downloads and their retry - the
  Locate map, and location editing.
- [view_locate.c](../src/view_locate.c): Places from nearby photos - its review, the bulk change made of the ticked
  groups, and its Undo. The groups are `df_suggest_nearby_places` in
  [model_index_summary.c](../src/model_index_summary.c); the write, its check of each item and the undo are
  [model_bulk_change.c](../src/model_bulk_change.c)'s, and taking a coordinate out is in
  [metadata.c](../src/metadata.c).
- [view_items.c](../src/view_items.c): the places row (`ID_PLACES_ROW`).
- [model_tile_cache.h](../src/model_tile_cache.h) and [model_tile_cache.c](../src/model_tile_cache.c): the
  persistent tile store and its limits.
- `exe/location-places.txt`, `exe/location-countries.txt` and `exe/location-states.txt`: the generated gazetteer, which
  `tools/generate_locations.py` builds. Each is read from beside the program, else from the data folder
  (`df_probe_data_file`).
