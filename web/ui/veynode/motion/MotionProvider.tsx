import type { ReactNode } from "react"
import { MotionConfig } from "motion/react"

import { transitions } from "./tokens"

/**
 * Put once around the app. Motion follows the person's reduced-motion setting (movement off,
 * opacity and colour kept, as the CSS does), and defaults to the design language's settle.
 */
export function MotionProvider({ children }: { children: ReactNode }) {
  return (
    <MotionConfig reducedMotion="user" transition={transitions.settle}>
      {children}
    </MotionConfig>
  )
}
