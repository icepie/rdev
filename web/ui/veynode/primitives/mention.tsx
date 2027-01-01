import type { CSSProperties, ReactNode } from "react"

/**
 * A name after an @, with the icon of what it is in the place of the sign, which is as wide as that (see `Mention Sign`).
 * Without an icon it is a command with its slash, and as wide as the plain words.
 */
export const Mention = ({
  icon,
  tint,
  children,
}: {
  icon?: ReactNode
  tint?: string | undefined
  children: ReactNode
}) => (
  <span
    data-slot="mention"
    data-plain={icon ? undefined : ""}
    data-tinted={tint ? "" : undefined}
    style={tint ? ({ "--mention-tint": tint } as CSSProperties) : undefined}
  >
    {icon && (
      <span data-slot="mention-sign">
        @<span data-slot="mention-icon">{icon}</span>
      </span>
    )}
    {children}
  </span>
)
