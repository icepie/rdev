// @vitest-environment jsdom
import { afterEach, expect, it, vi } from "vitest";
import { attachDesktopKeyboardLock } from "../ui/lib/desktop-keyboard-lock";

afterEach(() => { document.body.replaceChildren(); vi.restoreAllMocks(); });
function setup() {
 const stage=document.createElement("div");
 const target=document.createElement("canvas"); target.tabIndex=0;
 stage.append(target); document.body.append(stage); target.focus();
 const keyboard={lock:vi.fn().mockResolvedValue(undefined),unlock:vi.fn()};
 vi.spyOn(document,"hasFocus").mockReturnValue(true);
 Object.defineProperty(navigator,"keyboard",{value:keyboard,configurable:true});
 let fullscreen:Element|null=null;
 Object.defineProperty(document,"fullscreenElement",{get:()=>fullscreen,configurable:true});
 return {target,stage,keyboard,fullscreen:(el:Element|null)=>{fullscreen=el;document.dispatchEvent(new Event("fullscreenchange"));}};
}
it("locks supported shortcuts only for a focused fullscreen remote, never Escape",async()=>{
 const s=setup(); const detach=attachDesktopKeyboardLock(s.target,()=>true);
 expect(s.keyboard.lock).not.toHaveBeenCalled();
 s.fullscreen(s.stage); await Promise.resolve();
 expect(s.keyboard.lock).toHaveBeenCalledTimes(1);
 const keys=s.keyboard.lock.mock.calls[0][0];
 expect(keys).toContain("MetaLeft"); expect(keys).toContain("Tab"); expect(keys).not.toContain("Escape");
 s.fullscreen(null); expect(s.keyboard.unlock).toHaveBeenCalledTimes(1);
 detach();
});
it("unlocks on focus loss and cleanup",()=>{
 const s=setup();s.fullscreen(s.stage);
 const detach=attachDesktopKeyboardLock(s.target,()=>true);
 expect(s.keyboard.lock).toHaveBeenCalledTimes(1);
 window.dispatchEvent(new Event("blur"));expect(s.keyboard.unlock).toHaveBeenCalledTimes(1);
 detach(); expect(s.keyboard.unlock).toHaveBeenCalledTimes(1);
});
it("does not capture when control is unavailable or the viewer is unfocused",()=>{
 const s=setup();s.fullscreen(s.stage);
 const detach=attachDesktopKeyboardLock(s.target,()=>false);
 expect(s.keyboard.lock).not.toHaveBeenCalled();detach();
});
it("gracefully handles keyboard-lock denial",async()=>{
 const s=setup();s.keyboard.lock.mockRejectedValue(new Error("denied"));s.fullscreen(s.stage);
 const detach=attachDesktopKeyboardLock(s.target,()=>true);
 await Promise.resolve();await Promise.resolve();expect(s.keyboard.unlock).toHaveBeenCalledTimes(1);detach();
});
it("an old owner cannot unlock another viewer",async()=>{
 const s=setup();s.fullscreen(s.stage);
 let done!:()=>void;
 s.keyboard.lock.mockImplementationOnce(()=>new Promise<void>(resolve=>{done=resolve;}));
 const first=attachDesktopKeyboardLock(s.target,()=>true);
 const second=attachDesktopKeyboardLock(s.target,()=>true);
 first(); done();await Promise.resolve();
 expect(s.keyboard.unlock).not.toHaveBeenCalled();second();
 expect(s.keyboard.unlock).toHaveBeenCalledTimes(1);
});
