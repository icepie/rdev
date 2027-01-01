import { type ReactElement, type ReactNode, useState } from "react"

import { useIsMobileOnceClosed } from "../hooks/use-mobile"
import { Action, Actions } from "./actions"
import { Button } from "./button"
import { Dialog, DialogContent, DialogHeader, DialogTitle, DialogTrigger } from "./dialog"
import {
  DropdownMenu,
  DropdownMenuContent,
  DropdownMenuItem,
  DropdownMenuRadioGroup,
  DropdownMenuRadioItem,
  DropdownMenuSeparator,
  DropdownMenuTrigger,
} from "./dropdown-menu"

export type PickerProps = {
  /** Over the choices on a phone: what they are. */
  title: string
  /** What opens it, and what is on that. */
  button: ReactElement
  children: ReactNode
  /** `end`: a quiet word or two at the end of its row, about it. */
  choices: { id: string; name: string; icon?: ReactNode; end?: string | undefined; disabled?: boolean }[]
  value: string | undefined
  onChoose: (id: string) => void
  /** What else can be done there, under the choices. */
  more?: { name: string; end?: ReactNode; onClick: () => void }[]
  /** What is done there most, before all else: beside each other on a phone. */
  quick?: { name: string; icon: ReactNode; disabled?: boolean; onClick: () => void }[]
  /** Under the choices on a phone. What is done there leaves it open. */
  foot?: ReactNode
  /** Of the menu. */
  side?: "top" | "bottom"
  align?: "start" | "end"
  className?: string
}

/** One of several, chosen at a button: in a menu there, on a phone in a dialog, with rows for a finger. */
export function Picker(props: PickerProps) {
  const {
    title,
    button,
    children,
    choices,
    value,
    onChoose,
    more = [],
    quick = [],
    foot,
    side,
    align,
    className,
  } = props
  const [open, setOpen] = useState(false)
  const phone = useIsMobileOnceClosed(open)
  if (phone) {
    const last = (what: () => void) => () => {
      setOpen(false)
      what()
    }
    return (
      <Dialog open={open} onOpenChange={(to) => setOpen(to)}>
        <DialogTrigger render={button}>{children}</DialogTrigger>
        <DialogContent>
          <DialogHeader>
            <DialogTitle>{title}</DialogTitle>
          </DialogHeader>
          <div className="flex flex-col gap-3">
            {quick.length > 0 && (
              <div className="grid auto-cols-fr grid-flow-col gap-2">
                {quick.map(({ name, icon, disabled, onClick }) => (
                  <Button
                    key={name}
                    data-wide
                    variant="secondary"
                    className="h-auto flex-col gap-1.5 px-1 py-2.5"
                    disabled={disabled}
                    onClick={last(onClick)}
                  >
                    {icon}
                    {name}
                  </Button>
                ))}
              </div>
            )}
            {choices.length > 0 && (
              <Actions>
                {choices.map(({ id, end, ...choice }) => (
                  <Action
                    key={id}
                    {...choice}
                    end={end && <span className="flex-none text-muted-foreground">{end}</span>}
                    chosen={id === value}
                    onClick={last(() => onChoose(id))}
                  />
                ))}
              </Actions>
            )}
            {more.length > 0 && (
              <Actions>
                {more.map(({ name, end, onClick }) => (
                  <Action key={name} name={name} end={end} onClick={last(onClick)} />
                ))}
              </Actions>
            )}
            {foot}
          </div>
        </DialogContent>
      </Dialog>
    )
  }
  return (
    <DropdownMenu open={open} onOpenChange={(to) => setOpen(to)}>
      <DropdownMenuTrigger render={button}>{children}</DropdownMenuTrigger>
      <DropdownMenuContent side={side} align={align} className={className}>
        <DropdownMenuRadioGroup value={value} onValueChange={(id: string) => onChoose(id)}>
          {choices.map(({ id, name, icon, end, disabled }) => (
            <DropdownMenuRadioItem key={id} value={id} disabled={disabled} closeOnClick>
              {icon}
              <span className="truncate" title={name}>
                {name}
              </span>
              {end && <span className="ml-auto flex-none text-muted-foreground">{end}</span>}
            </DropdownMenuRadioItem>
          ))}
        </DropdownMenuRadioGroup>
        {quick.map(({ name, disabled, onClick }) => (
          <DropdownMenuItem key={name} disabled={disabled} onClick={onClick}>
            {name}
          </DropdownMenuItem>
        ))}
        {choices.length + quick.length > 0 && more.length > 0 && <DropdownMenuSeparator />}
        {more.map(({ name, end, onClick }) => (
          <DropdownMenuItem key={name} onClick={onClick}>
            {name}
            {end && <span className="ml-auto">{end}</span>}
          </DropdownMenuItem>
        ))}
      </DropdownMenuContent>
    </DropdownMenu>
  )
}
