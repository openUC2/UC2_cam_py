// Unit tests for the V4L2 layer (V4l2Device.h) that need no camera: pixel
// format codes, the enumeration over a made-up sysfs and /dev tree, and the
// counting of frames the driver dropped.
#include <catch2/catch_test_macros.hpp>

#include "CameraBase.h"
#include "V4l2Device.h"

#include <linux/videodev2.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace fs = std::filesystem;
namespace v4l2 = hik::v4l2;

namespace {

/// Unique, empty directory below the system temp dir; removed on destruction.
struct TempDir
{
    fs::path path;
    TempDir()
    {
        static int counter = 0;
        path = fs::temp_directory_path()
             / ("uc2cam_v4l2_test_" + std::to_string(::getpid()) + "_" + std::to_string(++counter));
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempDir() { std::error_code ec; fs::remove_all(path, ec); }
};

void writeFile(const fs::path& p, const std::string& text)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p) << text << "\n";
}

} // namespace

TEST_CASE("FourCC codes are built and named like V4L2 does", "[v4l2]")
{
    CHECK(v4l2::fourcc("YUYV") == V4L2_PIX_FMT_YUYV);
    CHECK(v4l2::fourcc("Y16") == V4L2_PIX_FMT_Y16);   // blank-padded
    CHECK(v4l2::fourcc("MJPG") == V4L2_PIX_FMT_MJPEG);
    CHECK(v4l2::fourccName(V4L2_PIX_FMT_YUYV) == "YUYV");
    CHECK(v4l2::fourccName(V4L2_PIX_FMT_Y16) == "Y16");
    CHECK(v4l2::fourccName(V4L2_PIX_FMT_SBGGR8) == "BA81");
}

TEST_CASE("The uncompressed V4L2 formats map to storable PFNC formats", "[v4l2]")
{
    struct Case { uint32_t fourcc; int64_t pfnc; };
    const Case cases[] = {
        { V4L2_PIX_FMT_YUYV, hik::pfnc::YUV422_8 },       { V4L2_PIX_FMT_UYVY, hik::pfnc::YUV422_8_UYVY },
        { V4L2_PIX_FMT_GREY, hik::pfnc::Mono8 },          { V4L2_PIX_FMT_Y10, hik::pfnc::Mono10 },
        { V4L2_PIX_FMT_Y12, hik::pfnc::Mono12 },          { V4L2_PIX_FMT_Y16, hik::pfnc::Mono16 },
        { V4L2_PIX_FMT_RGB24, hik::pfnc::RGB8 },          { V4L2_PIX_FMT_BGR24, hik::pfnc::BGR8 },
        { V4L2_PIX_FMT_SRGGB8, hik::pfnc::BayerRG8 },     { V4L2_PIX_FMT_SGRBG8, hik::pfnc::BayerGR8 },
        { V4L2_PIX_FMT_SGBRG8, hik::pfnc::BayerGB8 },     { V4L2_PIX_FMT_SBGGR8, hik::pfnc::BayerBG8 },
        { V4L2_PIX_FMT_SBGGR16, hik::pfnc::BayerBG16 },   { V4L2_PIX_FMT_SGRBG10, hik::pfnc::BayerGR10 },
    };
    for (const Case& c : cases)
    {
        INFO(v4l2::fourccName(c.fourcc));
        CHECK(v4l2::pfncFromFourcc(c.fourcc) == c.pfnc);
        CHECK(hik::pixelLayout(c.pfnc).supported);
    }
    // The Bayer names follow the pattern: RG16 is BayerRG16, GB12 BayerGB12.
    CHECK(std::string(hik::pixelLayout(v4l2::pfncFromFourcc(V4L2_PIX_FMT_SRGGB16)).name) == "BayerRG16");
    CHECK(std::string(hik::pixelLayout(v4l2::pfncFromFourcc(V4L2_PIX_FMT_SGBRG12)).name) == "BayerGB12");
    // Compressed or packed: not storable raw.
    CHECK(v4l2::pfncFromFourcc(V4L2_PIX_FMT_MJPEG) == 0);
    CHECK(v4l2::pfncFromFourcc(V4L2_PIX_FMT_H264) == 0);
    CHECK(v4l2::pfncFromFourcc(V4L2_PIX_FMT_SRGGB10P) == 0);
}

TEST_CASE("The connection type follows the USB speed in sysfs", "[v4l2]")
{
    CHECK(v4l2::connectionTypeFromSpeed("5000") == "USB3");
    CHECK(v4l2::connectionTypeFromSpeed("10000") == "USB3");
    CHECK(v4l2::connectionTypeFromSpeed("480") == "USB2");
    CHECK(v4l2::connectionTypeFromSpeed("12") == "USB2");
    CHECK(v4l2::connectionTypeFromSpeed("").empty());
    CHECK(v4l2::connectionTypeFromSpeed("fast").empty());
}

TEST_CASE("Frames the driver dropped are the gaps between sequence numbers", "[v4l2]")
{
    CHECK(v4l2::framesDroppedBetween(4, 5) == 0);
    CHECK(v4l2::framesDroppedBetween(4, 9) == 4);
    CHECK(v4l2::framesDroppedBetween(9, 0) == 0);   // a restarted stream counts from 0
    CHECK(v4l2::framesDroppedBetween(7, 7) == 0);
    CHECK(v4l2::framesDroppedBetween(0, 0xFFFFFFFFu) == 0xFFFFFFFEu);
}

TEST_CASE("scanNodes reads sysfs and the stable links of /dev/v4l", "[v4l2]")
{
    TempDir t;
    const fs::path sys = t.path / "sys";
    const fs::path dev = t.path / "dev";
    const fs::path classDir = sys / "class" / "video4linux";

    // A USB 3 camera with its image node (video4) and its metadata node (video5) ...
    const fs::path usb = sys / "devices" / "pci0000:00" / "usb4" / "4-2";
    writeFile(usb / "idVendor", "0bda");
    writeFile(usb / "idProduct", "5858");
    writeFile(usb / "product", "USB Camera3");
    writeFile(usb / "serial", "200901010001");
    writeFile(usb / "speed", "5000");
    fs::create_directories(usb / "4-2:1.0");
    // ... a USB 2 camera without a by-id name (video0) ...
    const fs::path usb2 = sys / "devices" / "pci0000:00" / "usb3" / "3-4";
    writeFile(usb2 / "idVendor", "1bcf");
    writeFile(usb2 / "idProduct", "2c99");
    writeFile(usb2 / "product", "HD Webcam");
    writeFile(usb2 / "speed", "480");
    fs::create_directories(usb2 / "3-4:1.0");
    // ... and a platform device that is no USB camera (video11, e.g. a codec of a Raspberry Pi).
    const fs::path codec = sys / "devices" / "platform" / "codec";
    fs::create_directories(codec);

    struct Node { const char* name; fs::path device; };
    for (const Node& n : { Node{ "video4", usb / "4-2:1.0" }, Node{ "video5", usb / "4-2:1.0" },
                           Node{ "video0", usb2 / "3-4:1.0" }, Node{ "video11", codec } })
    {
        fs::create_directories(classDir / n.name);
        fs::create_directory_symlink(n.device, classDir / n.name / "device");
        writeFile(dev / n.name, "");
    }
    fs::create_directories(classDir / "notavideo");   // not "videoN": ignored
    fs::create_directories(dev / "v4l" / "by-id");
    fs::create_directories(dev / "v4l" / "by-path");
    fs::create_symlink("../../video4", dev / "v4l" / "by-id" / "usb-Generic_USB_Camera3_200901010001-video-index0");
    fs::create_symlink("../../video5", dev / "v4l" / "by-id" / "usb-Generic_USB_Camera3_200901010001-video-index1");
    fs::create_symlink("../../video0", dev / "v4l" / "by-path" / "pci-0000:06:00.3-usb-0:4:1.0-video-index0");
    fs::create_symlink("../../video0", dev / "v4l" / "by-path" / "pci-0000:06:00.3-usbv2-0:4:1.0-video-index0");

    const std::vector<v4l2::NodeEntry> nodes = v4l2::scanNodes(sys.string(), dev.string());
    REQUIRE(nodes.size() == 4);
    // In node number order, not name order.
    CHECK(nodes[0].name == "video0");
    CHECK(nodes[1].name == "video4");
    CHECK(nodes[2].name == "video5");
    CHECK(nodes[3].name == "video11");

    const v4l2::NodeEntry& cam = nodes[1];
    CHECK(cam.node == (dev / "video4").string());
    CHECK(cam.byId == (dev / "v4l" / "by-id" / "usb-Generic_USB_Camera3_200901010001-video-index0").string());
    CHECK(cam.byPath.empty());
    CHECK(cam.usbId == "0bda:5858");
    CHECK(cam.product == "USB Camera3");
    CHECK(cam.serial == "200901010001");
    CHECK(cam.connectionType == "USB3");
    CHECK(nodes[2].byId == (dev / "v4l" / "by-id" / "usb-Generic_USB_Camera3_200901010001-video-index1").string());

    const v4l2::NodeEntry& webcam = nodes[0];
    CHECK(webcam.byId.empty());
    // The first by-path link in name order ("usb-" sorts before "usbv2-").
    CHECK(webcam.byPath == (dev / "v4l" / "by-path" / "pci-0000:06:00.3-usb-0:4:1.0-video-index0").string());
    CHECK(webcam.connectionType == "USB2");
    CHECK(webcam.serial.empty());

    const v4l2::NodeEntry& other = nodes[3];
    CHECK(other.usbId.empty());
    CHECK(other.connectionType.empty());
}

TEST_CASE("scanNodes finds nothing where there is no video4linux", "[v4l2]")
{
    TempDir t;
    CHECK(v4l2::scanNodes((t.path / "sys").string(), (t.path / "dev").string()).empty());
}

TEST_CASE("A node that is no V4L2 device is refused with a reason", "[v4l2]")
{
    TempDir t;
    writeFile(t.path / "video9", "");
    v4l2::Device d;
    std::string error;
    CHECK_FALSE(d.open((t.path / "video9").string(), &error));
    CHECK(error.find("no V4L2 device") != std::string::npos);
    CHECK_FALSE(d.open((t.path / "missing").string(), &error));
    CHECK(error.find("cannot open") != std::string::npos);
    CHECK_FALSE(d.isOpen());
}
