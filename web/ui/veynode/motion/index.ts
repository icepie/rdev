/*
 * Motion, through the design system: components use these, never "motion/react" directly, so
 * the numbers stay in one place. `motion` is Motion's async component: layout and drag code load
 * the first time something needs them, so the first page carries only Motion's shell.
 */
export {
  AnimatePresence,
  cancelFrame,
  frame,
  motion,
  Reorder,
  useDragControls,
  usePresence,
  useReducedMotion,
} from "motion/react"
export { MotionProvider } from "./MotionProvider"
export { hop, settle, shake } from "./signals"
export { shred } from "./shred"
export { duration, ease, transitions, wayMs } from "./tokens"
export { useBreath } from "./use-breath"
export { useRise } from "./use-rise"
export type { DragControls } from "motion/react"
