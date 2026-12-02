#ifndef UC2HIK_V4L2DEVICE_H
#define UC2HIK_V4L2DEVICE_H

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

/// @file V4l2Device.h
/// @brief Thin wrapper over the Linux V4L2 capture interface: enumeration,
///        formats, controls and mmap streaming of one video node.
///
/// Only the kernel's own interface (linux/videodev2.h): no libv4l, no SDK, so
/// it builds and runs the same on x86-64 and on a Raspberry Pi (aarch64).
/// Single-planar capture nodes only (V4L2_CAP_VIDEO_CAPTURE), which is what a
/// USB webcam (uvcvideo) offers.

namespace hik {
namespace v4l2 {

// ---------------------------------------------------------------------------
// Pixel formats
// ---------------------------------------------------------------------------

/// FourCC code of four characters, e.g. "YUYV" or "Y16 " (shorter: blank-padded).
uint32_t fourcc(const std::string& name);
/// The four characters of @p code, trailing blanks removed ("Y16").
std::string fourccName(uint32_t code);

/// PFNC code (CameraBase.h) of V4L2 pixel format @p fourccCode, or 0 if it
/// cannot be stored as is: compressed (MJPG, H264), packed or unknown.
/// YUYV -> YUV422_8, UYVY -> YUV422_8_UYVY, GREY/Y10/Y12/Y16 -> Mono8/10/12/16,
/// RGB3/BGR3 -> RGB8/BGR8, the Bayer formats with 8, 10, 12 and 16 bit (unpacked).
int64_t pfncFromFourcc(uint32_t fourccCode);

/// One frame size with its frame rates in images/s, fastest first.
struct FrameSize
{
    uint32_t            width  = 0;
    uint32_t            height = 0;
    std::vector<double> rates;
};

/// One pixel format a node offers.
struct Format
{
    uint32_t               fourcc = 0;
    std::string            description;
    bool                   compressed = false;
    std::vector<FrameSize> sizes;   ///< discrete sizes, as the driver lists them (duplicates merged)
};

/// A control (V4L2_CID_*) as the driver describes it.
struct Control
{
    uint32_t    id           = 0;
    std::string name;
    uint32_t    type         = 0;   ///< V4L2_CTRL_TYPE_*
    int32_t     minimum      = 0;
    int32_t     maximum      = 0;
    int32_t     step         = 1;
    int32_t     defaultValue = 0;
    uint32_t    flags        = 0;   ///< V4L2_CTRL_FLAG_*
    std::vector<std::pair<int32_t, std::string>> menu;   ///< menu controls: value -> name
};

// ---------------------------------------------------------------------------
// Enumeration
// ---------------------------------------------------------------------------

/// What sysfs and /dev/v4l/by-id tell about one video node (no ioctl).
struct NodeEntry
{
    std::string name;            ///< "video4"
    std::string node;            ///< "<devRoot>/video4"
    std::string byId;            ///< "<devRoot>/v4l/by-id/usb-...-video-index0", or ""
    std::string byPath;          ///< "<devRoot>/v4l/by-path/pci-...-video-index0", or ""
    std::string product;         ///< USB product name, or ""
    std::string serial;          ///< USB serial number, or ""
    std::string usbId;           ///< "0bda:5858", or "" if not USB
    std::string connectionType;  ///< "USB3" (>= 5000 Mbit/s), "USB2" (below), "" if not USB
};

/// Scan @p sysRoot/class/video4linux and @p devRoot/v4l/by-id and by-path,
/// sorted by node number. Parameters for the tests, which build such a tree.
std::vector<NodeEntry> scanNodes(const std::string& sysRoot = "/sys", const std::string& devRoot = "/dev");

/// "USB3" for a sysfs speed of 5000 Mbit/s or more, "USB2" below, "" if unknown.
std::string connectionTypeFromSpeed(const std::string& speedMbit);

/// Frames the driver dropped between two dequeued frames with the sequence
/// numbers @p last and @p next: next - last - 1, or 0 if next does not follow
/// last (a restarted stream counts from 0 again).
uint64_t framesDroppedBetween(uint32_t last, uint32_t next);

/// One camera that can be opened: a capture node with at least one storable format.
struct DeviceInfo
{
    /// Stable name: by-id (the same on any USB port), else by-path (the same in
    /// the same port; udev gives a by-id name only once, e.g. not to both nodes
    /// of a webcam with an IR camera, nor to two identical cameras), else the node.
    std::string path;
    std::string node;            ///< /dev/videoN
    std::string card;            ///< QUERYCAP card, e.g. "USB Camera3: USB Camera3"
    std::string model;           ///< USB product name, else the card
    std::string driver;          ///< e.g. "uvcvideo"
    std::string busInfo;         ///< e.g. "usb-0000:06:00.4-2"
    std::string serial;          ///< USB serial number, or ""
    std::string usbId;           ///< "0bda:5858", or ""
    std::string connectionType;  ///< "USB3", "USB2" or ""
};

/// The cameras that can be opened, in node order. @p usbOnly (default) leaves
/// out everything not on USB - on a Raspberry Pi that is the codec, ISP and
/// CSI receiver nodes, which are no webcams. Nodes that cannot be opened or
/// report no capture capability are skipped silently.
std::vector<DeviceInfo> listDevices(bool usbOnly = true);

// ---------------------------------------------------------------------------
// Device
// ---------------------------------------------------------------------------

/// One open video node. Not thread-safe: the owner serialises the calls
/// (V4l2Camera holds its own mutex); only waitFrame() and requeue() run on the
/// delivery thread while streaming.
class Device
{
public:
    /// One dequeued frame. It stays valid until requeue().
    struct Frame
    {
        uint32_t    index     = 0;
        const void* data      = nullptr;
        uint32_t    bytesUsed = 0;
        uint32_t    sequence  = 0;   ///< driver frame counter: a gap means lost frames
        uint32_t    flags     = 0;   ///< V4L2_BUF_FLAG_*
    };

    enum class Wait { Frame, Stopped, Error };

    Device() = default;
    ~Device();
    Device(const Device&)            = delete;
    Device& operator=(const Device&) = delete;

    /// Open @p path (also a by-id link) and read its capabilities.
    /// @return false with @p error when it is no streaming capture node.
    bool open(const std::string& path, std::string* error);
    void close();
    bool isOpen() const { return m_fd >= 0; }

    const std::string& path() const    { return m_path; }
    const std::string& card() const    { return m_card; }
    const std::string& driver() const  { return m_driver; }
    const std::string& busInfo() const { return m_busInfo; }

    /// Formats, sizes and frame rates (QUERYCAP-checked node required).
    std::vector<Format> formats() const;

    /// S_FMT. Fails (with @p error) when the driver chose another size or
    /// format, or pads the rows (bytesperline > width * bytes per pixel).
    bool setFormat(uint32_t fourccCode, uint32_t width, uint32_t height, uint32_t bytesPerPixel,
                   std::string* error);
    uint32_t width() const     { return m_width; }
    uint32_t height() const    { return m_height; }
    uint32_t fourccCode() const { return m_fourcc; }
    uint32_t sizeImage() const { return m_sizeImage; }

    /// S_PARM with 1/@p fps; @p applied receives what the driver set. Not
    /// while streaming (UVC answers EBUSY).
    bool setFrameRate(double fps, double& applied, std::string* error);
    bool getFrameRate(double& fps) const;

    /// @return false if the driver has no such control (or it is disabled).
    bool queryControl(uint32_t id, Control& out) const;
    bool getControl(uint32_t id, int32_t& value) const;
    bool setControl(uint32_t id, int32_t value, std::string* error);

    /// REQBUFS + mmap + QBUF of @p buffers buffers, then STREAMON.
    bool startStreaming(uint32_t buffers, std::string* error);
    /// STREAMOFF, unmap, free the buffers. Safe when not streaming.
    void stopStreaming();
    bool isStreaming() const { return m_streaming; }

    /// Block until a frame is ready (DQBUF) or @p stopFd becomes readable.
    /// Error: the device failed or is gone (unplugged), see @p error.
    Wait waitFrame(int stopFd, Frame& out, std::string* error);
    /// Give a frame from waitFrame() back to the driver.
    bool requeue(const Frame& frame, std::string* error);

private:
    struct Buffer
    {
        void*  start  = nullptr;
        size_t length = 0;
    };
    void unmapBuffers();

    int                 m_fd = -1;
    std::string         m_path;
    std::string         m_card;
    std::string         m_driver;
    std::string         m_busInfo;
    uint32_t            m_width = 0;
    uint32_t            m_height = 0;
    uint32_t            m_fourcc = 0;
    uint32_t            m_sizeImage = 0;
    std::vector<Buffer> m_buffers;
    bool                m_streaming = false;
};

} // namespace v4l2
} // namespace hik

#endif // UC2HIK_V4L2DEVICE_H
