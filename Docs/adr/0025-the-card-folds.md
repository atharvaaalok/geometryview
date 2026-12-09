# ADR 0025: The detail card folds to its head

Status: accepted (2026-12-09).

## Context

While an item is focused, its detail card shows what the item says: its tone, layer and place, its
title, its body, its facts and what it tones (ADR 0020, decision 7). In a window it stands at the
right; on a phone it spans the top of the view. Nothing folded it: Escape ends the focus itself, and
neither a link nor an item could ask for less.

In a small view the card takes much of it. A page that embeds the viewer (ADR 0024) in an 830 by 520
frame sees a card with a few lines of body and six facts cover a quarter to two fifths of the view;
at a phone's width it covers the model. A site can shorten what its items say, but that loses what
the card could still give when asked.

## Decisions

**1. The card folds to its head, and opens again.** Folded, the card is its head: the tone and
layer, the place among the items, the title, and which place is framed. Nothing below it is laid out,
Copy included. A round button at the right of the first line folds the card, showing a bar, and
opens it again, showing a cross. A click or tap anywhere on the head does the same, a bigger target
on a phone. A program's card folds the same way, to its first line, its program's name, and its
title; its controls wait for it to open.

**2. The core lays it out; each app keeps the state.** The card's content is laid out by the core
for every painter (the Mac's and the browser's), so the folded card and its button are too: the
button is a target of kind `GeoTargetDetail`, 1, as Copy is 0, drawn as rectangles alone so that
every painter draws it alike, with no glyph to find in a font. The app answers the button by calling
`geo_engine_set_detail_folded`; the core keeps what it was last told, and lays the card out to match
as the focus moves. The core never changes it on its own, so the app's copy is always the core's, and
nothing needs to be read back.

**3. It stays as the person leaves it,** from item to item, through leaving the focus and coming
back, for as long as the window or page is open. It isn't remembered from one visit to the next: an
open card is what a first-time visitor needs to see the card exists. A link asks for it folded with
`card=folded`: a parameter, not a property of the layer or the item, because the room is the page's
to know, not the layer's.

**4. What the folded card covers depends on where it stands.** The core frames the focused item and
places labels clear of what the app says the card covers, as insets from the view's edges.
- On a phone the card spans the view's width at the top, so the folded card covers exactly its own
  height: the app says so, following the card's height, and the next item is framed in the room
  below it.
- In a window or a frame the card stands at the right, under the view cube. As insets from the edges,
  a folded card there is either the whole right strip, as when it is open, or a top band as deep as
  the card's bottom, which in a 520-point frame leaves the model a sliver. It keeps the right strip:
  the item is framed beside the card, folded or open, so opening it never covers the focused item,
  and folding it gives the view below it back to the rest of the model. The camera doesn't move as
  the card folds or opens.

**5. No key.** Programs may take any letter or digit the viewer doesn't use, so a new viewer key
could take one an extension already has. In a browser the button is a button to the keyboard and to
a screen reader, with Enter and Space.

## Consequences

- An embedding page adds `card=folded` and the card is a line and a title until the person opens it.
- A program's card should put what matters most in its `title`, which is all a folded card shows.
- The open card's layout moved down by the few points the button stands taller than the first
  line, and that line's right side ends short of the button. The card's bytes changed, and the test
  that holds them, natively and in WebAssembly, holds the new ones.
- A window too narrow for the right strip to leave the model room still frames the item beside the
  card. Framing around a box rather than from the edges would let a folded card take only its
  corner; that waits for a need beyond this one.
