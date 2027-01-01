import { SearchIcon } from "lucide-react"
import type { ComponentProps } from "react"

import { Input } from "./input"

export type SearchInputProps = Omit<ComponentProps<typeof Input>, "type" | "placeholder"> & {
  /** What is searched, or by what: it is in the empty field. */
  label: string
}

/** The field over a list that leaves what has its words. */
export function SearchInput({ label, className, ...props }: SearchInputProps) {
  return (
    <div data-slot="search" className={className}>
      <SearchIcon />
      <Input
        type="search"
        aria-label={label}
        placeholder={label}
        enterKeyHint="search"
        autoCapitalize="none"
        autoCorrect="off"
        spellCheck={false}
        {...props}
      />
    </div>
  )
}
