// UMDF 2 filter above Microsoft's HidOverGatt driver, for the Xiaomi remote 2717:32B2.
// It presents the remote as a consumer control instead of a keyboard, and forwards
// everything else unchanged. Windows keeps keyboards to itself, and shifts the codes
// of this one by 0x27; it shares consumer controls, whose raw reports programs can read.
#define WIN32_NO_STATUS // ntstatus.h, from wdf.h, defines them all
#include <windows.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include <wdf.h>
#include <hidport.h>
#include <TraceLoggingProvider.h>

// {5B0C7C0E-6B0B-4D0E-9C55-3D2C0B7E1A42}
TRACELOGGING_DEFINE_PROVIDER(g_trace, "XiaomiRemoteFilter",
    (0x5b0c7c0e, 0x6b0b, 0x4d0e, 0x9c, 0x55, 0x3d, 0x2c, 0x0b, 0x7e, 0x1a, 0x42));

// The only descriptor that is changed: any other passes as it is.
static const BYTE g_expected[] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, 0x01, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00,
    0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x95, 0x01, 0x75, 0x08, 0x81, 0x01, 0x95, 0x05,
    0x75, 0x01, 0x05, 0x08, 0x19, 0x01, 0x29, 0x05, 0x91, 0x02, 0x95, 0x01, 0x75, 0x03, 0x91, 0x01,
    0x95, 0x06, 0x75, 0x08, 0x15, 0x28, 0x25, 0xFE, 0x05, 0x07, 0x19, 0x28, 0x29, 0xFE, 0x81, 0x00,
    0xC0,
};
// Usage Page (Consumer), Usage (Consumer Control). Same length as what it replaces.
static const BYTE g_collection[] = { 0x05, 0x0C, 0x09, 0x01 };

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD OnDeviceAdd;
static EVT_WDF_OBJECT_CONTEXT_CLEANUP OnDriverCleanup;
static EVT_WDF_IO_QUEUE_IO_DEFAULT OnRequest;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL OnDeviceControl;
static EVT_WDF_REQUEST_COMPLETION_ROUTINE OnDescriptor;

NTSTATUS DriverEntry(PDRIVER_OBJECT driverObject, PUNICODE_STRING registryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_OBJECT_ATTRIBUTES attributes;

    TraceLoggingRegister(g_trace);
    WDF_DRIVER_CONFIG_INIT(&config, OnDeviceAdd);
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.EvtCleanupCallback = OnDriverCleanup;

    NTSTATUS status = WdfDriverCreate(driverObject, registryPath, &attributes, &config, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        TraceLoggingUnregister(g_trace);
    }
    return status;
}

static void OnDriverCleanup(WDFOBJECT driver)
{
    UNREFERENCED_PARAMETER(driver);
    TraceLoggingUnregister(g_trace);
}

static NTSTATUS OnDeviceAdd(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    WDFDEVICE device;
    WDF_IO_QUEUE_CONFIG queue;

    UNREFERENCED_PARAMETER(driver);
    WdfFdoInitSetFilter(init);
    NTSTATUS status = WdfDeviceCreate(&init, WDF_NO_OBJECT_ATTRIBUTES, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    // Not power managed: the drivers around us decide when requests wait.
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue, WdfIoQueueDispatchParallel);
    queue.PowerManaged = WdfFalse;
    queue.EvtIoDefault = OnRequest;
    queue.EvtIoDeviceControl = OnDeviceControl;
    status = WdfIoQueueCreate(device, &queue, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    TraceLoggingWrite(g_trace, "DeviceAdded", TraceLoggingNTStatus(status, "status"));
    return status;
}

static void Forward(WDFQUEUE queue, WDFREQUEST request)
{
    WDF_REQUEST_SEND_OPTIONS options;

    WdfRequestFormatRequestUsingCurrentType(request);
    WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_SEND_AND_FORGET);
    if (!WdfRequestSend(request, WdfDeviceGetIoTarget(WdfIoQueueGetDevice(queue)), &options)) {
        WdfRequestComplete(request, WdfRequestGetStatus(request));
    }
}

static void OnRequest(WDFQUEUE queue, WDFREQUEST request)
{
    Forward(queue, request);
}

static void OnDeviceControl(WDFQUEUE queue, WDFREQUEST request, size_t outputLength, size_t inputLength, ULONG code)
{
    UNREFERENCED_PARAMETER(outputLength);
    UNREFERENCED_PARAMETER(inputLength);

    if (code != IOCTL_HID_GET_REPORT_DESCRIPTOR) {
        Forward(queue, request);
        return;
    }
    WdfRequestFormatRequestUsingCurrentType(request);
    WdfRequestSetCompletionRoutine(request, OnDescriptor, WDF_NO_CONTEXT);
    if (!WdfRequestSend(request, WdfDeviceGetIoTarget(WdfIoQueueGetDevice(queue)), WDF_NO_SEND_OPTIONS)) {
        WdfRequestComplete(request, WdfRequestGetStatus(request));
    }
}

static void OnDescriptor(WDFREQUEST request, WDFIOTARGET target, PWDF_REQUEST_COMPLETION_PARAMS params, WDFCONTEXT context)
{
    NTSTATUS status = params->IoStatus.Status;
    ULONG_PTR length = params->IoStatus.Information;
    WDFMEMORY memory;
    size_t size = 0;

    UNREFERENCED_PARAMETER(target);
    UNREFERENCED_PARAMETER(context);
    if (NT_SUCCESS(status) && NT_SUCCESS(WdfRequestRetrieveOutputMemory(request, &memory))) {
        BYTE *data = WdfMemoryGetBuffer(memory, &size);
        BOOLEAN known = length == sizeof(g_expected) && size >= sizeof(g_expected) &&
            memcmp(data, g_expected, sizeof(g_expected)) == 0;
        if (known) {
            memcpy(data, g_collection, sizeof(g_collection));
        }
        // The macro misleads the analyser: the length is bounded by the size of the buffer.
#pragma warning(suppress: 6385)
        TraceLoggingWrite(g_trace, "ReportDescriptor", TraceLoggingBoolean(known, "changed"),
            TraceLoggingBinary(data, (USHORT)min(min(length, size), 4096), "data"));
    } else {
        TraceLoggingWrite(g_trace, "ReportDescriptorFailed", TraceLoggingNTStatus(status, "status"));
    }
    WdfRequestCompleteWithInformation(request, status, length);
}
