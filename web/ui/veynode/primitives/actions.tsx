import type { PointerEvent, ReactNode } from "react"
import { CheckIcon, ChevronRightIcon } from "lucide-react"

import { Card } from "./card"
import { DialogHeader, DialogTitle } from "./dialog"
import { Item, ItemActions, ItemContent, ItemGroup, ItemMedia, ItemTitle } from "./item"
import { Switch } from "./switch"

/** The head of a dialog about one thing: its icon, its name and, quieter, where it is. */
export function DialogSubject({ icon, name, place }: { icon: ReactNode; name: ReactNode; place?: ReactNode }) {
  return (
    <DialogHeader className="flex-row items-center gap-3 text-left">
      {icon}
      <div className="min-w-0">
        <DialogTitle className="truncate leading-6">{name}</DialogTitle>
        {place && <p className="truncate text-sm text-muted-foreground">{place}</p>}
      </div>
    </DialogHeader>
  )
}

type ActionsProps = {
  destructive?: boolean
  /** What is under the names is there to be read, such as what a choice does: it may take three lines. */
  isRead?: boolean
  children: ReactNode
}

/** What can be done with a thing, for a finger: a card of rows. What takes something away has a card of its own. */
export function Actions({ destructive = false, isRead = false, children }: ActionsProps) {
  return (
    <Card size="sm" className={destructive ? "text-destructive" : undefined}>
      <ItemGroup data-read={isRead ? "" : undefined}>{children}</ItemGroup>
    </Card>
  )
}

export type CardPart = "only" | "first" | "middle" | "last"

/** Which part of its card a row is, of so many. */
export const partOf = (index: number, count: number): CardPart =>
  count === 1 ? "only" : index === 0 ? "first" : index === count - 1 ? "last" : "middle"

type ActionsRowProps = Pick<ActionsProps, "isRead" | "children"> & { part: CardPart }

/** One row of `Actions` with its part of the card, for a list that has only the rows in view in the page. */
export function ActionsRow({ part, isRead = false, children }: ActionsRowProps) {
  return (
    <Card size="sm" data-part={part}>
      <ItemGroup data-read={isRead ? "" : undefined}>{children}</ItemGroup>
    </Card>
  )
}

type ActionProps = {
  icon?: ReactNode
  name: ReactNode
  /** What there is to know about it, in a few words. More only in `<Actions isRead>`. */
  detail?: ReactNode
  /** One of several to choose from: whether it is the one. */
  chosen?: boolean
  /** After its name. */
  end?: ReactNode
  disabled?: boolean
  /** Under a field whose arrows go through the rows: whether they are at this one. The Tab key goes past it then. */
  isAt?: boolean
  onPointerMove?: (event: PointerEvent) => void
  onClick: () => void
}

const rowLook = "text-left active:bg-foreground/5 disabled:pointer-events-none disabled:opacity-50"

export function Action({
  icon,
  name,
  detail,
  chosen,
  end,
  disabled = false,
  isAt,
  onPointerMove,
  onClick,
}: ActionProps) {
  return (
    <div role="listitem">
      <Item
        size="sm"
        className={`${rowLook} ${isAt ? "bg-foreground/5" : ""}`}
        render={
          <button
            type="button"
            aria-pressed={chosen}
            disabled={disabled}
            tabIndex={isAt === undefined ? undefined : -1}
            onPointerMove={onPointerMove}
            onClick={onClick}
          />
        }
      >
        {icon && <ItemMedia variant="icon">{icon}</ItemMedia>}
        <Words name={name} detail={detail} />
        {end}
        {chosen && <CheckIcon className="size-5 flex-none" />}
      </Item>
    </div>
  )
}

type PageRowProps = Pick<ActionProps, "icon" | "name" | "disabled" | "onClick"> & { value: string | undefined }

/** Leads to where one of several is chosen, and says which one is. */
export function PageRow({ value, ...action }: PageRowProps) {
  return (
    <Action
      {...action}
      end={
        <ItemActions className="max-w-[50%] min-w-0">
          <span className="truncate text-muted-foreground">{value}</span>
          <ChevronRightIcon className="size-4 flex-none text-muted-foreground" />
        </ItemActions>
      }
    />
  )
}

/** Something that is on or off, as a row among the others. */
export function SwitchAction({
  icon,
  name,
  detail,
  checked,
  disabled = false,
  onChange,
}: Pick<ActionProps, "icon" | "name" | "detail" | "disabled"> & {
  checked: boolean
  onChange: (checked: boolean) => void
}) {
  return (
    <div role="listitem">
      <Item size="sm" className={`${rowLook} ${disabled ? "pointer-events-none opacity-50" : ""}`} render={<label />}>
        {icon && <ItemMedia variant="icon">{icon}</ItemMedia>}
        <Words name={name} detail={detail} />
        <Switch checked={checked} disabled={disabled} onCheckedChange={(to) => onChange(to)} />
      </Item>
    </div>
  )
}

function Words({ name, detail }: Pick<ActionProps, "name" | "detail">) {
  return (
    <ItemContent className="min-w-0">
      <ItemTitle>{name}</ItemTitle>
      {/* In a button, where no paragraph can be. */}
      {detail && (
        <span data-slot="item-description" className="line-clamp-3 text-muted-foreground">
          {detail}
        </span>
      )}
    </ItemContent>
  )
}
