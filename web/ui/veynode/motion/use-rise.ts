import { type RefObject, useLayoutEffect, useRef } from "react"

import { glideFrom, rise } from "./signals"

/** What a live line said that goes in this very commit: another one may come in its place. */
let gone: string | undefined

/**
 * For the element with the words of a line that says what goes on: other words rise into the place of the last ones.
 * `live`: it says what goes on now, as one line at a time does. So its words also rise when it takes the place of another
 * such line. When it is live no more and says the same, they glide to where the star before them was.
 */
export function useRise(words: string, live = false): RefObject<HTMLSpanElement | null> {
  const place = useRef<HTMLSpanElement>(null)
  const last = useRef<{ words: string; live: boolean; left?: number | undefined }>(undefined)
  useLayoutEffect(() => {
    const was = last.current ?? (live && gone !== undefined ? { words: gone, live } : undefined)
    const el = place.current
    // Only a live line glides away from where it is. To read it lays out the page, and a chat opens with many lines.
    const left = live ? el?.offsetLeft : undefined
    last.current = { words, live, left }
    if (!was || !el) return
    if (was.words !== words) rise(el)
    else if (was.live !== live && was.left !== undefined) glideFrom(el, was.left - el.offsetLeft)
  }, [words, live])
  useLayoutEffect(
    () => () => {
      if (last.current?.live) {
        gone = last.current.words
        queueMicrotask(() => (gone = undefined))
      }
      last.current = undefined
    },
    [],
  )
  return place
}
