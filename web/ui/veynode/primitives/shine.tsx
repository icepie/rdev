import type { ReactNode } from "react"

/** Words that are more than words: said to an agent, they do something. They are as wide as without it. */
export const Shine = ({ children }: { children: ReactNode }) => <span data-slot="shine">{children}</span>

/** A text in which these words shine. `words`: with the flag `g`. */
export function ShiningText({ text, words }: { text: string; words: RegExp | undefined }) {
  const found = words ? [...text.matchAll(words)] : []
  if (found.length === 0) return text
  return (
    <>
      {found.map(({ 0: word, index }, i) => {
        const before = found[i - 1]
        return [text.slice(before ? before.index + before[0].length : 0, index), <Shine key={index}>{word}</Shine>]
      })}
      {text.slice(found.at(-1)!.index + found.at(-1)![0].length)}
    </>
  )
}
