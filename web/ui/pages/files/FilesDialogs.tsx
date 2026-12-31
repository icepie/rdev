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

interface FilesDialogsProps {
  pwDialog: { deviceId: string; message: string } | null;
  pwValue: string;
  devicePasswordInputsHidden: boolean;
  onPwValueChange: (value: string) => void;
  onSubmitPassword: () => void;
  onCancelPassword: () => void;
  alertMsg: string;
  onClearAlert: () => void;
  t: (k: string) => string;
}

export function FilesDialogs({
  pwDialog,
  pwValue,
  devicePasswordInputsHidden,
  onPwValueChange,
  onSubmitPassword,
  onCancelPassword,
  alertMsg,
  onClearAlert,
  t,
}: FilesDialogsProps) {
  return (
    <>
      {/* Device password prompt */}
      <AlertDialog
        open={!!pwDialog}
        onOpenChange={(open) => {
          if (!open) onCancelPassword();
        }}
      >
        <AlertDialogContent>
          <AlertDialogHeader>
            <AlertDialogTitle>{t("common.password")}</AlertDialogTitle>
            <AlertDialogDescription>{pwDialog?.message}</AlertDialogDescription>
          </AlertDialogHeader>
          <form
            onSubmit={(e) => {
              e.preventDefault();
              onSubmitPassword();
            }}
          >
            {!devicePasswordInputsHidden && (
              <Input
                type="password"
                aria-label={t("common.password")}
                autoComplete="current-password"
                autoFocus
                value={pwValue}
                placeholder={t("terminal.passwordPlaceholder")}
                onChange={(e) => onPwValueChange(e.target.value)}
              />
            )}
            <AlertDialogFooter className="mt-4">
              <AlertDialogCancel type="button" onClick={onCancelPassword}>
                {t("common.cancel")}
              </AlertDialogCancel>
              <AlertDialogAction
                type="submit"
                disabled={!devicePasswordInputsHidden && !pwValue}
              >
                {t("common.connect")}
              </AlertDialogAction>
            </AlertDialogFooter>
          </form>
        </AlertDialogContent>
      </AlertDialog>

      {/* Async error alert (auth_fail / auth_required) */}
      <AlertDialog open={!!alertMsg} onOpenChange={(open) => !open && onClearAlert()}>
        <AlertDialogContent>
          <AlertDialogHeader>
            <AlertDialogTitle>{t("common.error")}</AlertDialogTitle>
            <AlertDialogDescription>{alertMsg}</AlertDialogDescription>
          </AlertDialogHeader>
          <AlertDialogFooter>
            <AlertDialogAction>{t("common.ok")}</AlertDialogAction>
          </AlertDialogFooter>
        </AlertDialogContent>
      </AlertDialog>
    </>
  );
}
