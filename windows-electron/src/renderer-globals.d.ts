import type { LauncherAPI, VektkoveAPI } from "./contracts";

declare global {
  interface Window {
    vektkove: VektkoveAPI;
    launcher: LauncherAPI;
  }
}

export {};
