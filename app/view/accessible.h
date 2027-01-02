#pragma once

class VirtualView;

// Exposes a VirtualView to screen readers as a list. Item objects exist only for the items
// that a client asked for.
void installVirtualViewAccessibility(); // idempotent
void virtualViewReset(VirtualView *);   // the items were replaced
void virtualViewFocusMoved(VirtualView *, int index);
