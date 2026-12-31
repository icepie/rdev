import { useState, type ReactNode } from "react";
import { cn } from "../../lib/utils";
import { Button } from "../../components/button";
import { Card, CardContent, CardHeader, CardTitle } from "../../components/card";
import {
  DropdownMenu,
  DropdownMenuContent,
  DropdownMenuItem,
  DropdownMenuTrigger,
} from "../../components/dropdown-menu";
import {
  Tooltip,
  TooltipContent,
  TooltipTrigger,
} from "../../components/tooltip";
import { DisclosureBody } from "../../components/disclosure-body";
import { Icon } from "../../components/icon";
import { CodeBlock } from "../../components/code-block";
import { COARSE_POINTER_HEADER_ICON_BUTTON_CLASS } from "../../components/coarse-pointer-sizing";
import { H, HTTP, SSH_HOST } from "./helpers";

/* ── Per-section copy menu: icon button + dropdown of individual commands ── */

function HintCopyMenu({
  section,
  items,
  copiedId,
  onCopy,
  t,
}: {
  section: string;
  items: { label: string; cmd: string }[];
  copiedId: string | null;
  onCopy: (id: string, text: string) => void;
  t: (k: string) => string;
}) {
  const itemId = (i: number) => `hint:${section}:${i}`;
  const anyCopied = items.some((_, i) => copiedId === itemId(i));
  return (
    <DropdownMenu>
      <Tooltip>
        <TooltipTrigger asChild>
          <DropdownMenuTrigger asChild>
            <Button
              variant="ghost"
              size="icon"
              aria-label={`${t("common.copy")}: ${section}`}
              className={cn(
                COARSE_POINTER_HEADER_ICON_BUTTON_CLASS,
                "shrink-0 text-muted-foreground hover:text-foreground",
                anyCopied && "text-success-foreground hover:text-success-foreground",
              )}
            >
              <Icon name={anyCopied ? "Check" : "Copy"} className="size-3.5" />
            </Button>
          </DropdownMenuTrigger>
        </TooltipTrigger>
        <TooltipContent side="top">{t("common.copy")}</TooltipContent>
      </Tooltip>
      <DropdownMenuContent align="end" className="max-w-[min(28rem,90vw)]">
        {items.map((it, i) => (
          <DropdownMenuItem
            key={i}
            onSelect={() => onCopy(itemId(i), it.cmd)}
            className="gap-2"
          >
            <span className="shrink-0 font-medium">{it.label}</span>
            <span className="min-w-0 flex-1 truncate font-mono text-xs text-muted-foreground">
              {it.cmd}
            </span>
            {copiedId === itemId(i) && (
              <Icon name="Check" className="size-4 text-success-foreground" />
            )}
          </DropdownMenuItem>
        ))}
      </DropdownMenuContent>
    </DropdownMenu>
  );
}

function HintSection({
  icon,
  title,
  children,
  copy,
}: {
  icon: string;
  title: string;
  children: ReactNode;
  copy?: {
    items: { label: string; cmd: string }[];
    copiedId: string | null;
    onCopy: (id: string, text: string) => void;
    t: (k: string) => string;
  };
}) {
  return (
    <section className="min-w-0">
      <h3 className="mb-2 flex items-center gap-1.5 text-sm font-semibold text-timeline-accent">
        <Icon name={icon} className="size-4" />
        {title}
        {copy && copy.items.length > 0 && (
          <span className="ml-auto">
            <HintCopyMenu
              section={title}
              items={copy.items}
              copiedId={copy.copiedId}
              onCopy={copy.onCopy}
              t={copy.t}
            />
          </span>
        )}
      </h3>
      <div className="flex flex-col gap-1">{children}</div>
    </section>
  );
}

function HintCode({ cmd, suffix }: { cmd: string; suffix?: string }) {
  const space = cmd.indexOf(" ");
  const head = space === -1 ? cmd : cmd.slice(0, space);
  const rest = space === -1 ? "" : cmd.slice(space);
  return (
    <CodeBlock className="py-1.5 text-muted-foreground">
      <span className="font-semibold text-foreground">{head}</span>
      {rest}
      {suffix && <span className="text-success-foreground">{"  " + suffix}</span>}
    </CodeBlock>
  );
}

function HintComment({ text }: { text: string }) {
  return <CodeBlock className="py-1.5 text-warning-text">{text}</CodeBlock>;
}

interface ConnectionHintsCardProps {
  hasDevices: boolean;
  sshPort: string;
  proxyAddr: string;
  copiedId: string | null;
  onCopy: (id: string, text: string) => void;
  t: (k: string) => string;
}

export function ConnectionHintsCard({
  hasDevices,
  sshPort: SP,
  proxyAddr: PP,
  copiedId,
  onCopy,
  t,
}: ConnectionHintsCardProps) {
  const [hintsOpenOverride, setHintsOpenOverride] = useState<boolean | null>(null);
  const hintsOpen = hintsOpenOverride ?? !hasDevices;

  const hintCopy = (items: { label: string; cmd: string }[]) => ({
    items,
    copiedId,
    onCopy,
    t,
  });

  return (
    <Card className="@container min-w-0 overflow-hidden">
      <CardHeader
        className={cn(
          "flex-row flex-wrap items-center justify-between gap-2 space-y-0 px-4 py-3",
          hintsOpen && "border-b border-border-seam",
        )}
      >
        <CardTitle className="flex items-center gap-2 text-sm font-semibold">
          <Icon name="Terminal" className="size-4 text-muted-foreground" />
          <span>{t("index.hintsTitle")}</span>
        </CardTitle>
        <Button
          variant="ghost"
          size="sm"
          className="h-8 gap-1.5 px-2.5 text-xs text-muted-foreground hover:text-foreground max-md:pointer-coarse:h-10"
          aria-expanded={hintsOpen}
          onClick={() => setHintsOpenOverride(!hintsOpen)}
        >
          <span>{hintsOpen ? t("index.hintsCollapse") : t("index.hintsExpand")}</span>
          <Icon
            name={hintsOpen ? "ChevronUp" : "ChevronDown"}
            className="size-3.5"
          />
        </Button>
      </CardHeader>
      <DisclosureBody open={hintsOpen}>
        <CardContent className="grid min-w-0 grid-cols-1 gap-5 p-4 @min-[680px]:grid-cols-2 @min-[1060px]:grid-cols-3 lg:p-5">
          <HintSection
            icon="Terminal"
            title={t("index.sshTitle")}
            copy={hintCopy([
              { label: "ssh", cmd: `ssh -p ${SP} '<deviceID>@${SSH_HOST}'` },
              { label: "scp", cmd: `scp -P ${SP} file '<deviceID>@${SSH_HOST}:/tmp/'` },
              { label: "sftp", cmd: `sftp -P ${SP} '<deviceID>@${SSH_HOST}'` },
              {
                label: "rsync",
                cmd: `rsync -az --delete -e "ssh -p ${SP}" ./local-dir/ '<deviceID>@${SSH_HOST}:/tmp/remote-dir/'`,
              },
            ])}
          >
            <HintCode cmd={`ssh -p ${SP} '<deviceID>@${SSH_HOST}'`} />
            <HintCode cmd={`scp -P ${SP} file '<deviceID>@${SSH_HOST}:/tmp/'`} />
            <HintCode cmd={`sftp -P ${SP} '<deviceID>@${SSH_HOST}'`} />
            <HintCode
              cmd={`rsync -az --delete -e "ssh -p ${SP}" ./local-dir/ '<deviceID>@${SSH_HOST}:/tmp/remote-dir/'`}
            />
          </HintSection>

          <HintSection
            icon="Monitor"
            title={t("index.remoteDesktopTitle")}
            copy={hintCopy([
              {
                label: "URL",
                cmd: `open '${HTTP}${H}/remote-desktop?device=<deviceID>'`,
              },
            ])}
          >
            <HintCode
              cmd={`open '${HTTP}${H}/remote-desktop?device=<deviceID>'`}
            />
          </HintSection>

          {PP && (
            <HintSection
              icon="Globe"
              title={t("index.proxyTitle")}
              copy={hintCopy([
                {
                  label: "HTTP",
                  cmd: `curl -x 'http://<deviceID>:<password>@${PP}' https://example.com`,
                },
                {
                  label: "SOCKS5",
                  cmd: `curl -x 'socks5://<deviceID>:<password>@${PP}' https://example.com`,
                },
              ])}
            >
              <HintCode
                cmd={`curl -x 'http://<deviceID>:<password>@${PP}' https://example.com`}
              />
              <HintCode
                cmd={`curl -x 'socks5://<deviceID>:<password>@${PP}' https://example.com`}
              />
              <HintComment text={t("index.proxyAuthComment")} />
            </HintSection>
          )}

          <HintSection
            icon="Workflow"
            title={t("index.forwardTitle")}
            copy={hintCopy([
              {
                label: "-L",
                cmd: `ssh -L 8080:localhost:80 -p ${SP} '<deviceID>@${SSH_HOST}'`,
              },
              {
                label: "-R",
                cmd: `ssh -R 3000:localhost:3000 -p ${SP} '<deviceID>@${SSH_HOST}'`,
              },
            ])}
          >
            <HintComment text={t("index.localForwardComment")} />
            <HintCode cmd={`ssh -L 8080:localhost:80 -p ${SP} '<deviceID>@${SSH_HOST}'`} />
            <HintComment text={t("index.remoteForwardComment")} />
            <HintCode
              cmd={`ssh -R 3000:localhost:3000 -p ${SP} '<deviceID>@${SSH_HOST}'`}
            />
          </HintSection>

          <HintSection
            icon="Github"
            title={t("index.gitTitle")}
            copy={hintCopy([
              {
                label: "clone",
                cmd: `git clone 'ssh://<deviceID>@${SSH_HOST}:${SP}/home/user/repo.git'`,
              },
              {
                label: "push",
                cmd: `git remote add device 'ssh://<deviceID>@${SSH_HOST}:${SP}/home/user/repo.git'`,
              },
            ])}
          >
            <HintComment text={t("index.gitCloneComment")} />
            <HintCode
              cmd={`git clone 'ssh://<deviceID>@${SSH_HOST}:${SP}/home/user/repo.git'`}
            />
            <HintComment text={t("index.gitPushComment")} />
            <HintCode
              cmd={`git remote add device 'ssh://<deviceID>@${SSH_HOST}:${SP}/home/user/repo.git'`}
            />
          </HintSection>

          <HintSection
            icon="Key"
            title={t("index.keyAuthTitle")}
            copy={hintCopy([
              {
                label: "pubkey",
                cmd: "cat ~/.ssh/id_ed25519.pub >> ~/.rdev/authorized_keys",
              },
              { label: "ssh", cmd: `ssh -p ${SP} '<deviceID>@${SSH_HOST}'` },
            ])}
          >
            <HintComment text={t("index.keyAuthComment")} />
            <HintCode cmd="cat ~/.ssh/id_ed25519.pub >> ~/.rdev/authorized_keys" />
            <HintCode
              cmd={`ssh -p ${SP} '<deviceID>@${SSH_HOST}'`}
              suffix={t("index.noPasswordComment")}
            />
          </HintSection>
        </CardContent>
      </DisclosureBody>
    </Card>
  );
}
