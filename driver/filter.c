// UMDF 2 filter above Microsoft's HidOverGatt driver, for the Xiaomi remote 2717:32B2.
// It presents the remote as a consumer control instead of a keyboard. Windows keeps
// keyboards to itself, and shifts the codes of this one by 0x27; it shares consumer
// controls, whose raw reports programs can read.
// It also adds a vendor collection for the microphone, see microphone.c.
#include "filter.h"

// {5B0C7C0E-6B0B-4D0E-9C55-3D2C0B7E1A42}
TRACELOGGING_DEFINE_PROVIDER(g_trace, "XiaomiRemoteFilter",
    (0x5b0c7c0e, 0x6b0b, 0x4d0e, 0x9c, 0x55, 0x3d, 0x2c, 0x0b, 0x7e, 0x1a, 0x42));

#define REPORT_BUTTONS 1
#define REPORT_COMMAND 4
#define REPORT_AUDIO 6
#define BUTTON_MICROPHONE 0x3E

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

// Added at the end: the microphone. Usage page FF00, usage 1.
static const BYTE g_microphone[] = {
    0x06, 0x00, 0xFF, 0x09, 0x01, 0xA1, 0x01, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08,
    0x85, REPORT_COMMAND, 0x95, 0x14, 0x09, 0x02, 0xB1, 0x02, // feature, 20 bytes: start or stop
    0x85, REPORT_AUDIO, 0x95, 1 + AUDIO_SIZE, 0x09, 0x03, 0x81, 0x02, // input: sequence number, packet
    0xC0,
};

// The command of the remote, without the report id; the fifth byte is 1 to start and 0 to stop.
static const BYTE g_command[20] = { 0x00, 0x00, 0x00, 0x80 };
#define COMMAND_SWITCH 4

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD OnDeviceAdd;
static EVT_WDF_OBJECT_CONTEXT_CLEANUP OnDriverCleanup;
static EVT_WDF_DEVICE_SELF_MANAGED_IO_INIT OnStart;
static EVT_WDF_DEVICE_SELF_MANAGED_IO_RESTART OnRestart;
static EVT_WDF_DEVICE_SELF_MANAGED_IO_CLEANUP OnCleanup;
static EVT_WDF_IO_QUEUE_IO_DEFAULT OnRequest;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL OnDeviceControl;
static EVT_WDF_IO_QUEUE_IO_CANCELED_ON_QUEUE OnReadCanceled;
static EVT_WDF_REQUEST_COMPLETION_ROUTINE OnDescriptor;
static EVT_WDF_REQUEST_COMPLETION_ROUTINE OnHidDescriptor;
static EVT_WDF_REQUEST_COMPLETION_ROUTINE OnLowerRead;
static EVT_WDF_REQUEST_COMPLETION_ROUTINE OnStopSent;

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

// The requests that the filter sends by itself.
static NTSTATUS CreateRequests(WDFDEVICE device, FILTER *filter)
{
    WDF_OBJECT_ATTRIBUTES attributes;
    WDFIOTARGET target = WdfDeviceGetIoTarget(device);

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = device;
    NTSTATUS status = WdfRequestCreate(&attributes, target, &filter->lowerRead);
    if (NT_SUCCESS(status)) status = WdfRequestCreate(&attributes, target, &filter->stopRequest);
    if (NT_SUCCESS(status)) status = WdfMemoryCreate(&attributes, NonPagedPoolNx, 0, sizeof(filter->buttonReports[0].data), &filter->lowerMemory, NULL);
    if (NT_SUCCESS(status)) status = WdfMemoryCreate(&attributes, NonPagedPoolNx, 0, 1 + sizeof(g_command), &filter->stopReport, NULL);
    // hidclass gives the report id to UMDF drivers as the length of the output buffer.
    if (NT_SUCCESS(status)) status = WdfMemoryCreate(&attributes, NonPagedPoolNx, 0, REPORT_COMMAND, &filter->stopId, NULL);
    return status;
}

static NTSTATUS OnDeviceAdd(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    WDFDEVICE device;
    WDF_IO_QUEUE_CONFIG queue;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_PNPPOWER_EVENT_CALLBACKS power;

    UNREFERENCED_PARAMETER(driver);
    WdfFdoInitSetFilter(init);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&power);
    power.EvtDeviceSelfManagedIoInit = OnStart;
    power.EvtDeviceSelfManagedIoRestart = OnRestart;
    power.EvtDeviceSelfManagedIoCleanup = OnCleanup;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &power);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, FILTER);
    NTSTATUS status = WdfDeviceCreate(&init, &attributes, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    FILTER *filter = GetFilter(device);
    InitializeSRWLock(&filter->lock);
    filter->buttons.reports = filter->buttonReports;
    filter->buttons.size = ARRAYSIZE(filter->buttonReports);
    filter->audio.reports = filter->audioReports;
    filter->audio.size = ARRAYSIZE(filter->audioReports);

    // Not power managed: the drivers around us decide when requests wait.
    WDF_IO_QUEUE_CONFIG_INIT(&queue, WdfIoQueueDispatchManual);
    queue.PowerManaged = WdfFalse;
    queue.EvtIoCanceledOnQueue = OnReadCanceled;
    status = WdfIoQueueCreate(device, &queue, WDF_NO_OBJECT_ATTRIBUTES, &filter->reads);
    if (NT_SUCCESS(status)) {
        status = CreateRequests(device, filter);
    }
    if (NT_SUCCESS(status)) {
        WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue, WdfIoQueueDispatchParallel);
        queue.PowerManaged = WdfFalse;
        queue.EvtIoDefault = OnRequest;
        queue.EvtIoDeviceControl = OnDeviceControl;
        status = WdfIoQueueCreate(device, &queue, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    }
    TraceLoggingWrite(g_trace, "DeviceAdded", TraceLoggingNTStatus(status, "status"));
    return status;
}

static NTSTATUS OnStart(WDFDEVICE device)
{
    MicrophoneInit(device); // the buttons work without it
    return STATUS_SUCCESS;
}

static NTSTATUS OnRestart(WDFDEVICE device)
{
    MicrophoneWake(device, TRUE);
    return STATUS_SUCCESS;
}

static void OnCleanup(WDFDEVICE device)
{
    MicrophoneCleanup(device);
}

// Reports: the buttons, read below, and the packets of the microphone share the reads of hidclass.

static void Push(FIFO *fifo, const BYTE *data, ULONG length)
{
    if (fifo->count == fifo->size) { // nobody reads: forget the oldest
        fifo->first = (fifo->first + 1) % fifo->size;
        fifo->count--;
    }
    REPORT *report = &fifo->reports[(fifo->first + fifo->count++) % fifo->size];
    report->length = (UCHAR)min(length, sizeof(report->data));
    memcpy(report->data, data, report->length);
}

static BOOLEAN Pop(FIFO *fifo, REPORT *report)
{
    if (fifo->count == 0) {
        return FALSE;
    }
    *report = fifo->reports[fifo->first];
    fifo->first = (fifo->first + 1) % fifo->size;
    fifo->count--;
    return TRUE;
}

// Gives the waiting reports to the waiting reads. One thread at a time, to keep their order.
static void Deliver(FILTER *filter)
{
    WDFREQUEST request;
    REPORT report = { 0 };

    AcquireSRWLockExclusive(&filter->lock);
    if (filter->delivering) {
        ReleaseSRWLockExclusive(&filter->lock);
        return;
    }
    filter->delivering = TRUE;
    while (filter->buttons.count + filter->audio.count > 0 && NT_SUCCESS(WdfIoQueueRetrieveNextRequest(filter->reads, &request))) {
        if (!Pop(&filter->buttons, &report)) {
            Pop(&filter->audio, &report);
        }
        ReleaseSRWLockExclusive(&filter->lock);

        WDFMEMORY memory = NULL;
        NTSTATUS status = report.length > 0 ? WdfRequestRetrieveOutputMemory(request, &memory) : STATUS_UNSUCCESSFUL;
        if (NT_SUCCESS(status)) {
            status = WdfMemoryCopyFromBuffer(memory, 0, report.data, report.length);
        }
        WdfRequestCompleteWithInformation(request, status, NT_SUCCESS(status) ? report.length : 0);

        AcquireSRWLockExclusive(&filter->lock);
    }
    filter->delivering = FALSE;
    ReleaseSRWLockExclusive(&filter->lock);
}

// A read failed below: so does one of hidclass, as it would without the filter.
static void FailRead(FILTER *filter, NTSTATUS status)
{
    WDFREQUEST request;
    if (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(filter->reads, &request))) {
        WdfRequestComplete(request, status);
    }
}

// Keeps one read below as long as hidclass waits for a report.
static void ReadBelow(WDFDEVICE device)
{
    FILTER *filter = GetFilter(device);
    WDFIOTARGET target = WdfDeviceGetIoTarget(device);
    WDF_REQUEST_REUSE_PARAMS reuse;
    ULONG waiting = 0;

    AcquireSRWLockExclusive(&filter->lock);
    WdfIoQueueGetState(filter->reads, &waiting, NULL);
    if (filter->reading || waiting == 0) {
        ReleaseSRWLockExclusive(&filter->lock);
        return;
    }
    filter->reading = TRUE;
    filter->cancelling = FALSE;
    ReleaseSRWLockExclusive(&filter->lock);

    WDF_REQUEST_REUSE_PARAMS_INIT(&reuse, WDF_REQUEST_REUSE_NO_FLAGS, STATUS_SUCCESS);
    NTSTATUS status = WdfRequestReuse(filter->lowerRead, &reuse);
    if (NT_SUCCESS(status)) {
        status = WdfIoTargetFormatRequestForIoctl(target, filter->lowerRead, IOCTL_HID_READ_REPORT, NULL, NULL, filter->lowerMemory, NULL);
    }
    if (NT_SUCCESS(status)) {
        WdfRequestSetCompletionRoutine(filter->lowerRead, OnLowerRead, device);
        if (WdfRequestSend(filter->lowerRead, target, WDF_NO_SEND_OPTIONS)) {
            return;
        }
        status = WdfRequestGetStatus(filter->lowerRead);
    }
    AcquireSRWLockExclusive(&filter->lock);
    filter->reading = FALSE;
    ReleaseSRWLockExclusive(&filter->lock);
    FailRead(filter, NT_SUCCESS(status) ? STATUS_UNSUCCESSFUL : status);
}

// The microphone would otherwise go on if the program that started it forgot it, or crashed.
static void StopListening(WDFDEVICE device)
{
    FILTER *filter = GetFilter(device);
    WDFIOTARGET target = WdfDeviceGetIoTarget(device);
    WDF_REQUEST_REUSE_PARAMS reuse;
    BYTE report[1 + sizeof(g_command)] = { REPORT_COMMAND };

    memcpy(report + 1, g_command, sizeof(g_command));
    WDF_REQUEST_REUSE_PARAMS_INIT(&reuse, WDF_REQUEST_REUSE_NO_FLAGS, STATUS_SUCCESS);
    NTSTATUS status = WdfRequestReuse(filter->stopRequest, &reuse);
    if (NT_SUCCESS(status)) status = WdfMemoryCopyFromBuffer(filter->stopReport, 0, report, sizeof(report));
    if (NT_SUCCESS(status)) status = WdfIoTargetFormatRequestForIoctl(target, filter->stopRequest, IOCTL_UMDF_HID_SET_FEATURE, filter->stopReport, NULL, filter->stopId, NULL);
    if (NT_SUCCESS(status)) {
        WdfRequestSetCompletionRoutine(filter->stopRequest, OnStopSent, device);
        if (WdfRequestSend(filter->stopRequest, target, WDF_NO_SEND_OPTIONS)) {
            return;
        }
        status = WdfRequestGetStatus(filter->stopRequest);
    }
    if (!NT_SUCCESS(status)) {
        TraceLoggingWrite(g_trace, "StopFailed", TraceLoggingNTStatus(status, "status"));
    }
    AcquireSRWLockExclusive(&filter->lock);
    filter->stopping = FALSE;
    ReleaseSRWLockExclusive(&filter->lock);
}

static void OnStopSent(WDFREQUEST request, WDFIOTARGET target, PWDF_REQUEST_COMPLETION_PARAMS params, WDFCONTEXT context)
{
    FILTER *filter = GetFilter((WDFDEVICE)context);

    UNREFERENCED_PARAMETER(request);
    UNREFERENCED_PARAMETER(target);
    TraceLoggingWrite(g_trace, "StopSent", TraceLoggingNTStatus(params->IoStatus.Status, "status"));
    AcquireSRWLockExclusive(&filter->lock);
    filter->stopping = FALSE;
    ReleaseSRWLockExclusive(&filter->lock);
}

static void OnLowerRead(WDFREQUEST request, WDFIOTARGET target, PWDF_REQUEST_COMPLETION_PARAMS params, WDFCONTEXT context)
{
    WDFDEVICE device = (WDFDEVICE)context;
    FILTER *filter = GetFilter(device);
    NTSTATUS status = params->IoStatus.Status;
    size_t size = 0;
    const BYTE *data = WdfMemoryGetBuffer(filter->lowerMemory, &size);
    ULONG length = (ULONG)min(params->IoStatus.Information, size);
    BOOLEAN stop = FALSE;

    UNREFERENCED_PARAMETER(request);
    UNREFERENCED_PARAMETER(target);
    AcquireSRWLockExclusive(&filter->lock);
    BOOLEAN cancelled = filter->cancelling;
    filter->reading = FALSE;
    if (NT_SUCCESS(status) && length > 0) {
        Push(&filter->buttons, data, length);
        if (data[0] == REPORT_BUTTONS) {
            BOOLEAN down = memchr(data + 1, BUTTON_MICROPHONE, length - 1) != NULL;
            stop = filter->buttonDown && !down && filter->listening && !filter->stopping;
            filter->buttonDown = down;
            if (stop) {
                filter->listening = FALSE;
                filter->stopping = TRUE;
            }
        }
    }
    ReleaseSRWLockExclusive(&filter->lock);

    if (NT_SUCCESS(status)) {
        Deliver(filter);
    } else if (!cancelled) {
        FailRead(filter, status);
        return; // hidclass decides whether to read again
    }
    if (stop) {
        StopListening(device);
    }
    ReadBelow(device);
}

// hidclass stops reading when nobody listens: a button pressed then must not come out later.
static void OnReadCanceled(WDFQUEUE queue, WDFREQUEST request)
{
    FILTER *filter = GetFilter(WdfIoQueueGetDevice(queue));
    ULONG waiting = 0;

    WdfRequestComplete(request, STATUS_CANCELLED);
    AcquireSRWLockExclusive(&filter->lock);
    WdfIoQueueGetState(queue, &waiting, NULL);
    BOOLEAN cancel = waiting == 0 && filter->reading && !filter->cancelling;
    if (cancel) {
        filter->cancelling = TRUE;
    }
    ReleaseSRWLockExclusive(&filter->lock);
    if (cancel) {
        WdfRequestCancelSentRequest(filter->lowerRead);
    }
}

void PushAudio(WDFDEVICE device, const BYTE *data, ULONG length)
{
    FILTER *filter = GetFilter(device);
    BYTE report[2 + AUDIO_SIZE] = { REPORT_AUDIO };

    if (length != AUDIO_SIZE) {
        return;
    }
    memcpy(report + 2, data, AUDIO_SIZE);
    AcquireSRWLockExclusive(&filter->lock);
    report[1] = filter->sequence++; // tells the reader about the lost packets
    Push(&filter->audio, report, sizeof(report));
    ReleaseSRWLockExclusive(&filter->lock);
    Deliver(filter);
}

// Requests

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

// Programs can only start and stop the microphone: nothing else reaches the remote.
static BOOLEAN AllowCommand(WDFDEVICE device, WDFREQUEST request, size_t inputLength)
{
    FILTER *filter = GetFilter(device);
    BYTE *data;
    size_t size;

    if (inputLength != 1 + sizeof(g_command) || !NT_SUCCESS(WdfRequestRetrieveInputBuffer(request, inputLength, &data, &size)) || data[0] != REPORT_COMMAND) {
        return FALSE;
    }
    const BYTE *command = data + 1;
    BYTE on = command[COMMAND_SWITCH];
    if (on > 1 || memcmp(command, g_command, COMMAND_SWITCH) != 0 ||
        memcmp(command + COMMAND_SWITCH + 1, g_command + COMMAND_SWITCH + 1, sizeof(g_command) - COMMAND_SWITCH - 1) != 0) {
        return FALSE;
    }
    AcquireSRWLockExclusive(&filter->lock);
    BOOLEAN allowed = !on || filter->buttonDown; // it only listens while its button is held
    if (allowed && on && !filter->listening) { // a new recording
        filter->audio.count = 0;
        filter->sequence = 0;
    }
    if (allowed) {
        filter->listening = on;
    }
    ReleaseSRWLockExclusive(&filter->lock);
    if (allowed && on) {
        MicrophoneWake(device, FALSE);
    }
    return allowed;
}

static void OnDeviceControl(WDFQUEUE queue, WDFREQUEST request, size_t outputLength, size_t inputLength, ULONG code)
{
    WDFDEVICE device = WdfIoQueueGetDevice(queue);
    FILTER *filter = GetFilter(device);
    NTSTATUS status;

    UNREFERENCED_PARAMETER(outputLength);
    switch (code) {
    case IOCTL_HID_READ_REPORT:
        status = WdfRequestForwardToIoQueue(request, filter->reads);
        if (!NT_SUCCESS(status)) {
            WdfRequestComplete(request, status);
            return;
        }
        Deliver(filter);
        ReadBelow(device);
        return;
    case IOCTL_UMDF_HID_SET_FEATURE: {
        BOOLEAN allowed = AllowCommand(device, request, inputLength);
        TraceLoggingWrite(g_trace, "Command", TraceLoggingBoolean(allowed, "allowed"),
            TraceLoggingUInt64(inputLength, "input"), TraceLoggingUInt64(outputLength, "output"));
        if (!allowed) {
            WdfRequestComplete(request, STATUS_INVALID_PARAMETER);
            return;
        }
        Forward(queue, request);
        return;
    }
    case IOCTL_HID_GET_REPORT_DESCRIPTOR:
    case IOCTL_HID_GET_DEVICE_DESCRIPTOR:
        WdfRequestFormatRequestUsingCurrentType(request);
        WdfRequestSetCompletionRoutine(request, code == IOCTL_HID_GET_REPORT_DESCRIPTOR ? OnDescriptor : OnHidDescriptor, WDF_NO_CONTEXT);
        if (!WdfRequestSend(request, WdfDeviceGetIoTarget(device), WDF_NO_SEND_OPTIONS)) {
            WdfRequestComplete(request, WdfRequestGetStatus(request));
        }
        return;
    default:
        Forward(queue, request);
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
            if (size >= sizeof(g_expected) + sizeof(g_microphone)) {
                memcpy(data + sizeof(g_expected), g_microphone, sizeof(g_microphone));
                length += sizeof(g_microphone);
            }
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

// hidclass asks for as many bytes of report descriptor as this one announces.
static void OnHidDescriptor(WDFREQUEST request, WDFIOTARGET target, PWDF_REQUEST_COMPLETION_PARAMS params, WDFCONTEXT context)
{
    WDFMEMORY memory;
    size_t size = 0;

    UNREFERENCED_PARAMETER(target);
    UNREFERENCED_PARAMETER(context);
    if (NT_SUCCESS(params->IoStatus.Status) && NT_SUCCESS(WdfRequestRetrieveOutputMemory(request, &memory))) {
        PHID_DESCRIPTOR hid = WdfMemoryGetBuffer(memory, &size);
        if (size >= sizeof(*hid) && hid->DescriptorList[0].wReportLength == sizeof(g_expected)) {
            hid->DescriptorList[0].wReportLength = sizeof(g_expected) + sizeof(g_microphone);
        }
    }
    WdfRequestCompleteWithInformation(request, params->IoStatus.Status, params->IoStatus.Information);
}
