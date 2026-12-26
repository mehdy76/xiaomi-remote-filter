# Records the microphone of the remote while its button is held, without administrator rights.
# Usage: microphone.ps1 [-Seconds 60] [-Recordings 3] [-Path recording.wav]
param([int]$Seconds = 60, [int]$Recordings = 3, [string]$Path = "$PWD\recording.wav", [switch]$Quiet)
$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;
using Microsoft.Win32.SafeHandles;

public static class Remote {
    const string Interface = "{4d1e55b2-f16f-11cf-88cb-001111000030}";
    [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern SafeFileHandle CreateFileW(string name, uint access, uint share, IntPtr security, uint creation, uint flags, IntPtr template);
    [DllImport("kernel32", SetLastError = true)]
    static extern bool ReadFile(SafeFileHandle file, byte[] data, int size, out int read, IntPtr overlapped);
    [DllImport("hid", SetLastError = true)] static extern bool HidD_SetFeature(SafeFileHandle file, byte[] report, int size);
    [DllImport("hid", SetLastError = true)] static extern bool HidD_SetNumInputBuffers(SafeFileHandle file, int count);
    [DllImport("hid")] static extern bool HidD_GetPreparsedData(SafeFileHandle file, out IntPtr data);
    [DllImport("hid")] static extern bool HidD_FreePreparsedData(IntPtr data);
    [DllImport("hid")] static extern int HidP_GetCaps(IntPtr data, ushort[] caps);

    static readonly int[] Steps = { 7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767 };
    static readonly int[] Moves = { -1, -1, -1, -1, 2, 4, 6, 8 };

    static string buttons, microphone;
    static SafeFileHandle command;
    static readonly object Lock = new object();
    static List<byte[]> packets = new List<byte[]>();
    static int expected, lost, done;
    static bool started;
    public static List<short> Samples = new List<short>();
    public static List<string> Log = new List<string>();

    static SafeFileHandle Open(string name) { return CreateFileW(name, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero); }

    public static bool Find(string[] instances) {
        foreach (string instance in instances) {
            string name = @"\\?\" + instance.Replace('\\', '#') + "#" + Interface;
            using (SafeFileHandle file = Open(name)) {
                IntPtr data;
                if (file.IsInvalid || !HidD_GetPreparsedData(file, out data)) continue;
                ushort[] caps = new ushort[32];
                HidP_GetCaps(data, caps);
                HidD_FreePreparsedData(data);
                if (caps[1] == 0x000C && caps[0] == 1) buttons = name;
                if (caps[1] == 0xFF00 && caps[0] == 1) microphone = name;
            }
        }
        return buttons != null && microphone != null;
    }

    static void Listen(string name, Action<byte[]> received) {
        SafeFileHandle file = Open(name);
        if (file.IsInvalid) throw new Win32Exception(Marshal.GetLastWin32Error());
        HidD_SetNumInputBuffers(file, 512);
        Thread thread = new Thread(delegate() {
            byte[] data = new byte[64];
            int read;
            while (ReadFile(file, data, data.Length, out read, IntPtr.Zero)) {
                byte[] report = new byte[read];
                Array.Copy(data, report, read);
                received(report);
            }
            lock (Lock) Log.Add("read stopped: " + new Win32Exception(Marshal.GetLastWin32Error()).Message);
        });
        thread.IsBackground = true;
        thread.Start();
    }

    static void Switch(bool on) {
        byte[] report = new byte[21];
        report[0] = 4; report[4] = 0x80; report[5] = (byte)(on ? 1 : 0);
        if (!HidD_SetFeature(command, report, report.Length)) lock (Lock) Log.Add((on ? "start: " : "stop: ") + new Win32Exception(Marshal.GetLastWin32Error()).Message);
    }

    static void Button(byte[] report) {
        bool down = report.Length > 1 && Array.IndexOf(report, (byte)0x3E, 1) > 0;
        if (down == started) return;
        started = down;
        if (down) {
            lock (Lock) { packets.Clear(); expected = 0; lost = 0; }
            Switch(true);
        } else {
            Thread.Sleep(100); // the filter stops the microphone by itself when the button is released
            lock (Lock) Decode();
            done++;
        }
    }

    static void Packet(byte[] report) {
        if (report.Length != 22 || report[0] != 6) return;
        lock (Lock) {
            lost += (byte)(report[1] - expected);
            expected = (byte)(report[1] + 1);
            packets.Add(report);
        }
    }

    static void Decode() {
        int value = 0, index = 0, peak = 0;
        foreach (byte[] report in packets) {
            for (int i = 2; i < 22; i++) {
                foreach (int code in new int[] { report[i] >> 4, report[i] & 15 }) {
                    int change = Steps[index] * (1 + 2 * (code & 7)) >> 3;
                    value = Math.Max(-32768, Math.Min(32767, (code & 8) != 0 ? value - change : value + change));
                    index = Math.Max(0, Math.Min(88, index + Moves[code & 7]));
                    peak = Math.Max(peak, Math.Abs(value));
                    Samples.Add((short)value);
                }
            }
        }
        Samples.AddRange(new short[8000]);
        Log.Add(string.Format("recording {0}: {1} packets, {2} lost, {3:0.0} s, peak {4}", done + 1, packets.Count, lost, packets.Count / 400.0, peak));
    }

    public static void Run(int seconds, int recordings) {
        command = Open(microphone);
        Listen(microphone, Packet);
        Listen(buttons, Button);
        DateTime end = DateTime.Now.AddSeconds(seconds);
        while (DateTime.Now < end && done < recordings) Thread.Sleep(50);
        if (started) Switch(false);
    }

    public static void Save(string path) {
        int peak = 1;
        foreach (short sample in Samples) peak = Math.Max(peak, Math.Abs((int)sample));
        double gain = Math.Min(20, 26000.0 / peak); // the remote records quietly
        using (BinaryWriter file = new BinaryWriter(File.Create(path))) {
            file.Write(new char[] { 'R', 'I', 'F', 'F' }); file.Write(36 + Samples.Count * 2);
            file.Write(new char[] { 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ' }); file.Write(16);
            file.Write((short)1); file.Write((short)1); file.Write(16000); file.Write(32000); file.Write((short)2); file.Write((short)16);
            file.Write(new char[] { 'd', 'a', 't', 'a' }); file.Write(Samples.Count * 2);
            foreach (short sample in Samples) file.Write((short)(sample * gain));
        }
    }
}
'@
$instances = @(Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like 'HID\*' -and $_.InstanceId -match '2717_PID&32B2' } | ForEach-Object InstanceId)
if (-not [Remote]::Find($instances)) { throw 'Remote not found, or the installed filter has no microphone' }
if (-not $Quiet) { Write-Output "Hold the microphone button and speak ($Recordings times, $Seconds s at most)..." }
[Remote]::Run($Seconds, $Recordings)
[Remote]::Log
if ([Remote]::Samples.Count) { [Remote]::Save($Path); "Saved: $Path" } else { 'Nothing recorded' }
[Environment]::Exit(0) # the reads never end by themselves
