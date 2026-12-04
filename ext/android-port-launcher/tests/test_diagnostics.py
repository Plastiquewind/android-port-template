"""Exercise the production report and clipboard failure handling without Android."""
import os
from pathlib import Path
import subprocess
import tempfile


def check(root, folder):
    with tempfile.TemporaryDirectory(prefix="diagnostics-", dir=folder) as temporary:
        work = Path(temporary)
        stubs = {
            "android/content/Context.java": '''package android.content;
public class Context {
    public ClipboardManager clipboard;
    public android.content.pm.PackageManager manager = new android.content.pm.PackageManager();
    public android.content.pm.PackageManager getPackageManager(){return manager;}
    public String getPackageName(){return "org.example.game";}
    public <T>T getSystemService(Class<T> type){return type.cast(clipboard);}
}''',
            "android/content/ClipData.java": '''package android.content;
public class ClipData {
    public String text;
    public static ClipData newPlainText(String label,String text){ClipData c=new ClipData();c.text=text;return c;}
}''',
            "android/content/ClipboardManager.java": '''package android.content;
public class ClipboardManager {
    public ClipData clip;public boolean denied;
    public void setPrimaryClip(ClipData value){if(denied)throw new SecurityException();clip=value;}
}''',
            "android/content/pm/PackageInfo.java": '''package android.content.pm;
public class PackageInfo {
    public String versionName="1.2";public int versionCode=7;
    public long getLongVersionCode(){return 4294967303L;}
}''',
            "android/content/pm/PackageManager.java": '''package android.content.pm;
public class PackageManager {
    public boolean missing;
    public static class NameNotFoundException extends Exception{}
    public PackageInfo getPackageInfo(String name,int flags)throws NameNotFoundException{
        if(missing)throw new NameNotFoundException();return new PackageInfo();
    }
}''',
            "android/os/Build.java": '''package android.os;
public class Build {
    public static String[] SUPPORTED_ABIS={"arm64-v8a"};
    public static class VERSION {public static int SDK_INT=37;public static String RELEASE="17";}
}''',
            "android/view/InputDevice.java": '''package android.view;
public class InputDevice {
    public static final int SOURCE_KEYBOARD=0x101,SOURCE_DPAD=0x201,SOURCE_GAMEPAD=0x401,SOURCE_TOUCHSCREEN=0x1002,
        SOURCE_MOUSE=0x2002,SOURCE_STYLUS=0x4002,SOURCE_TOUCHPAD=0x100008,SOURCE_JOYSTICK=0x1000010;
    public static InputDevice[] devices=new InputDevice[0];
    public static boolean broken;
    final String name;final int sources,vendor,product;final boolean virtual;
    public InputDevice(String name,int sources,int vendor,int product,boolean virtual){
        this.name=name;this.sources=sources;this.vendor=vendor;this.product=product;this.virtual=virtual;
    }
    public static int[] getDeviceIds(){
        if(broken)throw new IllegalStateException();
        int[] ids=new int[devices.length];for(int i=0;i<ids.length;++i)ids[i]=i;return ids;
    }
    public static InputDevice getDevice(int id){return devices[id];}
    public String getName(){return name;}
    public int getSources(){return sources;}
    public int getVendorId(){return vendor;}
    public int getProductId(){return product;}
    public boolean isVirtual(){return virtual;}
}''',
            "port/launcher/DiagnosticsCheck.java": '''package port.launcher;
import android.view.InputDevice;
public class DiagnosticsCheck {
    public static void main(String[] args){
        android.content.Context c=new android.content.Context();
        String report=Diagnostics.report(c,"Edition","GPU","Vulkan","ASTC","disk full");
        for(String part:new String[]{"org.example.game","1.2 (4294967303)","Edition","API 37","arm64-v8a","GPU","Vulkan","ASTC","disk full",
                                     "Input devices: none"})
            assert report.contains(part):part;
        InputDevice.devices=new InputDevice[]{
            new InputDevice("Virtual",InputDevice.SOURCE_KEYBOARD,0,0,true),
            new InputDevice("touch_panel",InputDevice.SOURCE_TOUCHSCREEN,0,0,false),
            new InputDevice("vendor-helper",InputDevice.SOURCE_JOYSTICK|InputDevice.SOURCE_KEYBOARD,0x2717,0x1a,false),
            new InputDevice("Pad",InputDevice.SOURCE_GAMEPAD|InputDevice.SOURCE_JOYSTICK|InputDevice.SOURCE_DPAD,0x45e,0x2e0,false)};
        report=Diagnostics.report(c,"","","","",null);
        assert !report.contains("Virtual"):report;
        assert report.contains("\\n  touch_panel (0000:0000): touchscreen"):report;
        assert report.contains("\\n  vendor-helper (2717:001a): joystick, keyboard"):report;
        assert report.contains("\\n  Pad (045e:02e0): gamepad, joystick, dpad"):report;
        InputDevice.broken=true;
        assert Diagnostics.report(c,"","","","",null).contains("Input devices: unavailable");
        InputDevice.broken=false;InputDevice.devices=new InputDevice[0];
        android.os.Build.VERSION.SDK_INT=26;
        assert Diagnostics.report(c,"","","","",null).contains("1.2 (7)");
        c.manager.missing=true;
        report=Diagnostics.report(c,"","","","","");
        assert report.contains("Version: ?")&&report.contains("Last error: none");
        assert !Diagnostics.copy(c,report);
        c.clipboard=new android.content.ClipboardManager();
        assert Diagnostics.copy(c,report)&&c.clipboard.clip.text.equals(report);
        c.clipboard.denied=true;assert !Diagnostics.copy(c,report);
        assert Diagnostics.textures(false,true,true,false,null).equals("not used by this port");
        assert Diagnostics.textures(true,false,true,false,null).contains("GPU");
        assert Diagnostics.textures(true,true,false,false,null).contains("game files");
        assert Diagnostics.textures(true,true,true,true,null).equals("checking");
        assert Diagnostics.textures(true,true,true,false,null).equals("not checked yet");
        TextureBackend.Scan scan=new TextureBackend.Scan();
        assert Diagnostics.textures(true,true,true,false,scan).equals("original DXT");
        scan.converted=TextureBackend.ETC2;scan.originalsRemoved=true;
        assert Diagnostics.textures(true,true,true,false,scan).equals("converted to ETC2, originals removed");
        scan.failure="unreadable";
        assert Diagnostics.textures(true,true,true,false,scan).equals("check failed: unreadable");
        System.out.println("PASS diagnostics: fields, API versions, missing metadata, input devices, clipboard success/unavailable/denied, texture line");
    }
}''',
        }
        sources = [root / "android/src/port/launcher/Diagnostics.java", root / "android/src/port/launcher/TextureBackend.java"]
        for name, text in stubs.items():
            path = work / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")
            sources.append(path)
        java = Path(os.environ["JAVA_HOME"]) / "bin"
        subprocess.run(list(map(str, [java / "javac.exe", "--release", "8", "-d", work, *sources])), check=True)
        subprocess.run(list(map(str, [java / "java.exe", "-ea", "-cp", work, "port.launcher.DiagnosticsCheck"])), check=True)
    return True


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="launcher-diagnostics-") as temporary:
        check(Path(__file__).resolve().parents[1], Path(temporary))
