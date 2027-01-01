/**
 * The `data-slot` of a trigger, but only of one that is drawn by itself. One that is drawn as something else, as a
 * `Button`, keeps that one's: the looks in `styles/` go by it.
 */
export const ownSlot = (slot: string, { render }: { render?: unknown }) => (render ? {} : { "data-slot": slot })
