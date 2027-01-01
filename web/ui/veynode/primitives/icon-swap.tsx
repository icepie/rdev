import { type ReactNode, useState } from "react"

/**
 * One of several icons in the same place. When `shown` changes, the icon that was there shrinks away while the next one
 * grows in; the one it starts with is just there.
 */
function IconSwap<Name extends string>({ shown, icons }: { shown: Name; icons: Record<Name, ReactNode> }) {
  const [[now, before], setNames] = useState<[Name, Name?]>([shown])
  if (now !== shown) setNames([shown, now])
  return (
    <span data-slot="icon-swap" data-swapped={before === undefined ? undefined : ""}>
      {/* In the order they are given, so that none is moved: one that is put in anew has nothing to go from. */}
      {(Object.keys(icons) as Name[])
        .filter((name) => name === now || name === before)
        .map((name) => (
          <span key={name} data-shown={name === now ? "" : undefined}>
            {icons[name]}
          </span>
        ))}
    </span>
  )
}

export { IconSwap }
