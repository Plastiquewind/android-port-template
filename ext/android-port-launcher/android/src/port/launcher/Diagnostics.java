package port.launcher;

import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.os.Build;
import android.view.InputDevice;

/** A report the player can copy, without device identifiers or a list of personal folders. */
final class Diagnostics {
    static String report(Context context, String edition, String gpu, String renderer, String textures, String error) {
        String version = "?";
        try {
            PackageInfo info = context.getPackageManager().getPackageInfo(context.getPackageName(), 0);
            version = info.versionName + " (" + (Build.VERSION.SDK_INT >= 28 ? info.getLongVersionCode() : info.versionCode) + ")";
        } catch (PackageManager.NameNotFoundException ignored) { }
        return "Package: " + context.getPackageName() + "\nVersion: " + version + "\nGame: " + edition
            + "\nAndroid: " + Build.VERSION.RELEASE + " (API " + Build.VERSION.SDK_INT + ")"
            + "\nABI: " + String.join(", ", Build.SUPPORTED_ABIS) + "\nGPU: " + gpu + "\nRenderer: " + renderer
            + "\nTextures: " + textures + "\nLast error: " + (error == null || error.isEmpty() ? "none" : error)
            + "\nInput devices:" + inputDevices();
    }

    /** The texture line of the report, in English like the rest of it. The launcher's own status line says
     *  "Checking…" whenever it has no result yet, which in a report is wrong when no check ever ran. */
    static String textures(boolean used, boolean gpuKnown, boolean filesReady, boolean scanning, TextureBackend.Scan scan) {
        if (!used) return "not used by this port";
        if (!gpuKnown) return "not checked (GPU not checked yet)";
        if (!filesReady) return "not checked (game files not ready)";
        if (scanning) return "checking";
        if (scan == null) return "not checked yet";
        if (scan.failure != null) return "check failed: " + scan.failure;
        if (scan.converted == 0) return "original DXT";
        return "converted to " + (scan.converted == TextureBackend.ASTC ? "ASTC" : "ETC2")
            + (scan.originalsRemoved ? ", originals removed" : "");
    }

    /** Every physical input device with what it reports to be. A built-in device that claims a gamepad or
     *  joystick source makes a game think a controller is connected, so the report shows them all. */
    static String inputDevices() {
        StringBuilder text = new StringBuilder();
        try {
            for (int id : InputDevice.getDeviceIds()) {
                InputDevice device = InputDevice.getDevice(id);
                if (device == null || device.isVirtual()) continue;
                text.append("\n  ").append(device.getName()).append(" (")
                    .append(String.format(java.util.Locale.ROOT, "%04x:%04x", device.getVendorId(), device.getProductId()))
                    .append(")").append(sourceNames(device.getSources()));
            }
        } catch (RuntimeException unavailable) { return " unavailable"; }
        return text.length() == 0 ? " none" : text.toString();
    }

    static String sourceNames(int sources) {
        StringBuilder names = new StringBuilder();
        int[] masks = {InputDevice.SOURCE_GAMEPAD, InputDevice.SOURCE_JOYSTICK, InputDevice.SOURCE_DPAD, InputDevice.SOURCE_KEYBOARD,
            InputDevice.SOURCE_MOUSE, InputDevice.SOURCE_TOUCHSCREEN, InputDevice.SOURCE_TOUCHPAD, InputDevice.SOURCE_STYLUS};
        String[] labels = {"gamepad", "joystick", "dpad", "keyboard", "mouse", "touchscreen", "touchpad", "stylus"};
        for (int i = 0; i < masks.length; ++i)
            if ((sources & masks[i]) == masks[i]) names.append(names.length() == 0 ? ": " : ", ").append(labels[i]);
        return names.toString();
    }

    static boolean copy(Context context, String report) {
        try {
            ClipboardManager clipboard = context.getSystemService(ClipboardManager.class);
            if (clipboard == null) return false;
            clipboard.setPrimaryClip(ClipData.newPlainText("Launcher diagnostics", report));
            return true;
        } catch (RuntimeException unavailable) { return false; }
    }
}
