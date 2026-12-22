/**
 * Renders the plugin crash dialog without Steam and checks the exit code text it shows.
 * An exit status must not be labelled as a signal: exit status 1 is not SIGHUP.
 */

import { expect, mock, test } from "bun:test";
import * as shim from "../harness/client-shim";

type Element = { type: any; props: Record<string, any> };
let shown: Element | undefined;
const pluginSelf = { platformType: 0 };

const createElement = (type: any, props: Record<string, any>): Element => ({ type, props });
const jsxRuntime = { jsx: createElement, jsxs: createElement, jsxDEV: createElement, Fragment: "fragment" };
mock.module("react/jsx-runtime", () => jsxRuntime);
mock.module("react/jsx-dev-runtime", () => jsxRuntime);

// The dialog's own code runs unchanged; only Steam's components and window are stand-ins.
mock.module("@steambrew/sdk", () => ({
    ...shim,
    pluginSelf,
    ConfirmModal: "ConfirmModal",
    DialogButton: "DialogButton",
    DialogControlsSection: "DialogControlsSection",
    DialogControlsSectionHeader: "DialogControlsSectionHeader",
    Field: "Field",
    Logger: class {
        log() {}
        warn() {}
        error() {}
    },
    IconsModule: { ExclamationPoint: "ExclamationPoint" },
    Navigation: {},
    findClassModule: () => ({}),
    showModal: (element: Element) => {
        shown = element;
        return { Close() {} };
    },
}));
(globalThis as any).SteamClient = { Settings: { GetCurrentLanguage: async () => "english" } };
mock.module("../../frontend/settings/logs", () => ({ setLogViewerAutoSelect() {} }));

const { showPluginCrashModal } = await import("../../frontend/components/PluginCrashModal");
const { OSType } = await import("../../frontend/types");

/** The text of every <code> element below `node`. */
function codeTexts(node: any): string[] {
    if (Array.isArray(node)) return node.flatMap(codeTexts);
    if (!node?.props) return [];
    return node.type === "code" ? [String(node.props.children)] : codeTexts(node.props.children);
}

let dialogs = 0;
function exitCodeText(platform: number, exitCode: number, signaled?: boolean): string {
    pluginSelf.platformType = platform;
    shown = undefined;
    showPluginCrashModal({ plugin: `plugin-${dialogs++}`, exitCode, signaled });
    const texts = codeTexts(shown!.type(shown!.props));
    expect(texts).toHaveLength(1);
    return texts[0];
}

for (const [name, platform] of [["Linux", OSType.Linux], ["macOS", OSType.Darwin]] as const) {
    test(`crash dialog on ${name} tells exit codes and signals apart`, () => {
        expect(exitCodeText(platform, 1, false)).toBe("Exit code 1");
        expect(exitCodeText(platform, 1)).toBe("Exit code 1");
        expect(exitCodeText(platform, 0, false)).toBe("Exit status unavailable");
        expect(exitCodeText(platform, 11, true)).toBe("Signal 11 — SIGSEGV (Segmentation fault)");
        expect(exitCodeText(platform, 1, true)).toBe("Signal 1 — SIGHUP (Hangup)");
        expect(exitCodeText(platform, 64, true)).toBe("Signal 64");
    });
}

test("crash dialog on Windows shows the code in hex", () => {
    expect(exitCodeText(OSType.Windows, 1, false)).toBe("0x00000001 (Error)");
    expect(exitCodeText(OSType.Windows, 0xc0000005, false)).toBe("0xC0000005 (Access Violation)");
    expect(exitCodeText(OSType.Windows, 0xdeadbeef, false)).toBe("0xDEADBEEF");
});
