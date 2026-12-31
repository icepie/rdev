import { ThreadRenameDialog, type RenameTarget } from "../../components/agent/thread-rename-dialog";
import { CreateProjectDialog } from "../../components/agent/create-project-dialog";
import type { DirListing } from "../../components/agent/remote-path-browser";
import { useDevicePassword } from "../../hooks/use-device-password";
import { useServerCapabilities } from "../../lib/server-capabilities";
import { Input } from "../../components/input";
import {
  AlertDialog,
  AlertDialogAction,
  AlertDialogCancel,
  AlertDialogContent,
  AlertDialogDescription,
  AlertDialogFooter,
  AlertDialogHeader,
  AlertDialogTitle,
} from "../../components/alert-dialog";
import type { DeleteTarget } from "./constants";

interface AgentDialogsProps {
  device: string;
  thread: string;
  cwd: string;
  ready: boolean;
  authing: boolean;
  authError: string;
  renameTarget: RenameTarget | null;
  renameOpen: boolean;
  deleteTarget: DeleteTarget | null;
  deleteBusy: boolean;
  managementError: string;
  createProjectOpen: boolean;
  onRenameCommit: (id: string, title: string, targetDevice?: string) => boolean;
  onCloseRename: () => void;
  onCloseDelete: () => void;
  onConfirmDelete: () => void;
  onCreateProjectOpenChange: (open: boolean) => void;
  listDir: (path: string) => Promise<DirListing>;
  mkdirDir: (path: string) => Promise<void>;
  onSubmitCwd: (path: string) => void;
  onSubmitPassword: (pw: string) => boolean;
  onCancelPassword: () => void;
  t: (k: string, v?: Record<string, string | number>) => string;
}

export function AgentDialogs({
  device,
  thread,
  cwd,
  ready,
  authing,
  authError,
  renameTarget,
  renameOpen,
  deleteTarget,
  deleteBusy,
  managementError,
  createProjectOpen,
  onRenameCommit,
  onCloseRename,
  onCloseDelete,
  onConfirmDelete,
  onCreateProjectOpenChange,
  listDir,
  mkdirDir,
  onSubmitCwd,
  onSubmitPassword,
  onCancelPassword,
  t,
}: AgentDialogsProps) {
  return (
    <>
      {/* bb-style in-app rename dialog (no native prompt). */}
      {renameTarget && (
        <ThreadRenameDialog
          target={renameTarget}
          open={renameOpen}
          disabled={!ready}
          onCommit={onRenameCommit}
          onClose={onCloseRename}
          t={t}
        />
      )}

      {/* Delete confirmation (no native confirm); the target is the current
       * thread from the header menu or any sidebar row. */}
      <AlertDialog
        open={deleteTarget !== null}
        onOpenChange={(open) => {
          if (!open && !deleteBusy) onCloseDelete();
        }}
      >
        <AlertDialogContent>
          <AlertDialogHeader>
            <AlertDialogTitle>{t("agent.deleteThread")}</AlertDialogTitle>
            <AlertDialogDescription>
              {t("agent.deleteThreadConfirm", { title: deleteTarget?.title || "" })}
              <span className="mt-2 block">{t("agent.deleteStopsTasks")}</span>
            </AlertDialogDescription>
          </AlertDialogHeader>
          {managementError && (
            <p role="alert" className="text-sm text-destructive-text">
              {managementError}
            </p>
          )}
          <AlertDialogFooter>
            <AlertDialogCancel disabled={deleteBusy}>{t("common.cancel")}</AlertDialogCancel>
            <AlertDialogAction
              className="bg-destructive text-destructive-foreground hover:bg-destructive/90"
              disabled={deleteBusy || !ready}
              onClick={(event) => {
                event.preventDefault();
                onConfirmDelete();
              }}
            >
              {t("common.delete")}
            </AlertDialogAction>
          </AlertDialogFooter>
        </AlertDialogContent>
      </AlertDialog>

      {/* bb ProjectPathDialog (create mode): browse the device filesystem,
       * submit sets the thread cwd. */}
      <CreateProjectDialog
        key={JSON.stringify([device, thread])}
        open={createProjectOpen}
        disabled={!ready}
        onOpenChange={onCreateProjectOpenChange}
        initialPath={cwd}
        listDir={listDir}
        mkdir={mkdirDir}
        onSubmit={onSubmitCwd}
        t={t}
      />

      {/* Device password dialog */}
      <PasswordDialog
        open={authing}
        device={device}
        error={authError}
        onSubmit={onSubmitPassword}
        onCancel={onCancelPassword}
        t={t}
      />
    </>
  );
}

/* ── Device password dialog ── */

function PasswordDialog({
  open,
  device,
  error,
  onSubmit,
  onCancel,
  t,
}: {
  open: boolean;
  device: string;
  error: string;
  onSubmit: (pw: string) => boolean | void;
  onCancel: () => void;
  t: (k: string, v?: Record<string, string | number>) => string;
}) {
  const { devicePasswordInputsHidden } = useServerCapabilities();
  const { value, setValue, busy, submit } = useDevicePassword({
    device,
    open,
    error,
    onSubmit,
  });

  return (
    <AlertDialog
      open={open}
      onOpenChange={(next) => {
        if (!next) onCancel();
      }}
    >
      <AlertDialogContent>
        <AlertDialogHeader>
          <AlertDialogTitle>{t("terminal.authTitle")}</AlertDialogTitle>
          <AlertDialogDescription>{t("terminal.authDesc", { id: device })}</AlertDialogDescription>
        </AlertDialogHeader>
        <form
          onSubmit={(e) => {
            e.preventDefault();
            submit();
          }}
        >
          {!devicePasswordInputsHidden && (
            <Input
              type="password"
              aria-label={t("common.password")}
              autoComplete="current-password"
              autoFocus
              value={value}
              placeholder={t("terminal.passwordPlaceholder")}
              onChange={(e) => setValue(e.target.value)}
            />
          )}
          {error && (
            <div role="alert" className="mt-2 text-xs text-destructive-text">
              {error}
            </div>
          )}
          <AlertDialogFooter className="mt-4">
            <AlertDialogCancel type="button" onClick={onCancel}>
              {t("common.cancel")}
            </AlertDialogCancel>
            <AlertDialogAction
              type="submit"
              disabled={busy || (!devicePasswordInputsHidden && !value)}
            >
              {busy ? t("common.connecting") : t("common.connect")}
            </AlertDialogAction>
          </AlertDialogFooter>
        </form>
      </AlertDialogContent>
    </AlertDialog>
  );
}
