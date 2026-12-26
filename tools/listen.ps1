# Shows what the remote sends to an ordinary program (Raw Input). Needs no administrator.
param([int]$Seconds = 60, [string]$Out)
$ErrorActionPreference = 'Stop'
Add-Type -ReferencedAssemblies System.Windows.Forms -TypeDefinition @'
using System; using System.Runtime.InteropServices; using System.Windows.Forms;
public class Listener : NativeWindow {
  [StructLayout(LayoutKind.Sequential)] struct RID { public ushort page, usage; public uint flags; public IntPtr target; }
  [DllImport("user32.dll", SetLastError=true)] static extern bool RegisterRawInputDevices(RID[] d, uint n, uint size);
  [DllImport("user32.dll")] static extern uint GetRawInputData(IntPtr h, uint cmd, byte[] data, ref uint size, uint header);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern uint GetRawInputDeviceInfoW(IntPtr h, uint cmd, char[] data, ref uint size);
  readonly Action<string> say;
  public Listener(Action<string> say) {
    this.say = say; CreateHandle(new CreateParams());
    RID[] d = { new RID { page = 1, usage = 6, flags = 0x100, target = Handle }, new RID { page = 0x0C, usage = 1, flags = 0x100, target = Handle } };
    if (!RegisterRawInputDevices(d, 2, (uint)Marshal.SizeOf(typeof(RID)))) throw new System.ComponentModel.Win32Exception();
  }
  protected override void WndProc(ref Message m) {
    if (m.Msg == 0xFF) {
      uint size = 0; GetRawInputData(m.LParam, 0x10000003, null, ref size, 24);
      byte[] b = new byte[size]; GetRawInputData(m.LParam, 0x10000003, b, ref size, 24);
      IntPtr device = new IntPtr(BitConverter.ToInt64(b, 8));
      uint n = 0; GetRawInputDeviceInfoW(device, 0x20000007, null, ref n);
      char[] c = new char[n + 1]; GetRawInputDeviceInfoW(device, 0x20000007, c, ref n);
      if (new string(c).ToUpperInvariant().Contains("VID&012717_PID&32B2")) { // never show other keyboards
        if (BitConverter.ToUInt32(b, 0) == 2) say("REPORT " + BitConverter.ToString(b, 32, b.Length - 32));
        else say("KEY    vk=" + BitConverter.ToUInt16(b, 30).ToString("X2"));
      }
    }
    base.WndProc(ref m);
  }
}
'@
$say = [Action[string]] { param($m) $line = '{0:HH:mm:ss.fff} {1}' -f (Get-Date), $m; Write-Host $line; if ($Out) { Add-Content $Out $line } }
$listener = New-Object Listener $say
$end = (Get-Date).AddSeconds($Seconds)
while ((Get-Date) -lt $end) { [Windows.Forms.Application]::DoEvents(); Start-Sleep -Milliseconds 5 }
$listener.DestroyHandle()
