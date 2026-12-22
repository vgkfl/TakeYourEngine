#include <Editor/base/EditorProjectPreview.hpp>
#include <Editor/base/ImageFit.hpp>

#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <unistd.h>

namespace fs = std::filesystem;

void Check(bool condition, const char* message) {
    if (condition) return;
    std::cerr << message << '\n';
    std::exit(1);
}

std::string Read(const fs::path& path) {
    std::ifstream stream(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), {}};
}

int main() {
    const auto wide = tye::editor::FitImage(152, 90, 1024, 576);
    const auto tall = tye::editor::FitImage(152, 90, 576, 1024);
    Check(wide.X == 0 && wide.Y > 0 && wide.Width == 152 &&
          std::abs(wide.Width / wide.Height - 16.f / 9.f) < 1e-5f &&
          tall.Y == 0 && tall.X > 0 && tall.Height == 90 &&
          std::abs(tall.Width / tall.Height - 9.f / 16.f) < 1e-5f,
          "project cards contain landscape and portrait previews without stretching or cropping");
    const auto details = tye::editor::FitImage(600, 240, 1024, 576);
    Check(details.Height == 240 && details.X > 0 && details.Y == 0 &&
          details.Width <= 600, "wide detail boxes center the full camera image");
    @autoreleasepool {
        char pattern[] = "/tmp/tye-project-preview-XXXXXX";
        const auto* temporary = mkdtemp(pattern);
        Check(temporary != nullptr, "create isolated preview fixture");
        const fs::path root(temporary);
        fs::create_directories(root / ".tye/User");
        fs::create_directories(root / ".tye/Settings");
        std::ofstream(root / ".tye/project.json") << "{}";
        const auto layout = (root / ".tye/User" / "layout.ini").string();
        const auto imagePath = root / ".tye" / "last-preview.png";
        // Red, green / blue, white; padded rows exercise stride and orientation.
        const std::array<std::uint8_t, 24> pixels{
            255,0,0,255, 0,255,0,255, 7,7,7,7,
            0,0,255,255, 255,255,255,255, 8,8,8,8};
        Check(tye::editor::ProjectPreviewEnabled(layout.c_str()) &&
            tye::editor::SaveProjectPreview(layout.c_str(), pixels.data(), 2, 2, 12),
            "project writes its own fixed preview");
        NSData* bytes = [NSData dataWithContentsOfFile:
            [NSString stringWithUTF8String:imagePath.c_str()]];
        CGImageSourceRef source = CGImageSourceCreateWithData((__bridge CFDataRef)bytes, nullptr);
        CGImageRef image = source ? CGImageSourceCreateImageAtIndex(source, 0, nullptr) : nullptr;
        Check(image && CGImageGetWidth(image) == 2 && CGImageGetHeight(image) == 2,
              "saved preview decodes as a PNG with exact dimensions");
        CFDataRef decoded = CGDataProviderCopyData(CGImageGetDataProvider(image));
        const auto* decodedPixels = CFDataGetBytePtr(decoded);
        const auto stride = CGImageGetBytesPerRow(image);
        Check(decodedPixels[0] == 255 && decodedPixels[1] == 0 && decodedPixels[2] == 0 &&
            decodedPixels[stride] == 0 && decodedPixels[stride + 2] == 255,
            "PNG preserves RGBA channels and top-left row order");
        CFRelease(decoded);
        CGImageRelease(image);
        CFRelease(source);
        const auto previous = Read(imagePath);
        Check(!tye::editor::SaveProjectPreview(layout.c_str(), pixels.data(), 2, 2, 4) &&
            !tye::editor::SaveProjectPreview(layout.c_str(), pixels.data(), 1025, 1, 4100) &&
            Read(imagePath) == previous, "invalid image preserves the previous preview");
        std::ofstream(root / ".tye/Settings/Preview.json") << R"({"saveOnClose":false})";
        Check(!tye::editor::ProjectPreviewEnabled(layout.c_str()) &&
            !tye::editor::SaveProjectPreview(layout.c_str(), pixels.data(), 2, 2, 12) &&
            Read(imagePath) == previous, "Hub opt-out does not overwrite its saved file");
        std::ofstream(root / ".tye/Settings/Preview.json") << "invalid json";
        Check(!tye::editor::ProjectPreviewEnabled(layout.c_str()), "invalid configuration fails closed");
        fs::remove(root / ".tye/Settings/Preview.json");
        fs::remove(imagePath);
        fs::create_directory(imagePath);
        Check(!tye::editor::SaveProjectPreview(layout.c_str(), pixels.data(), 2, 2, 12) &&
            fs::is_directory(imagePath), "failed atomic publication preserves existing target");
        fs::remove(imagePath);
        const auto outside = root / "outside.png";
        std::ofstream(outside) << "preserve";
        fs::create_symlink(outside, imagePath);
        Check(!tye::editor::SaveProjectPreview(layout.c_str(), pixels.data(), 2, 2, 12) &&
            Read(outside) == "preserve", "preview refuses a symlink target");
        fs::remove(imagePath);
        fs::remove_all(root / ".tye");
        fs::create_directory(root / "outside");
        fs::create_directory_symlink(root / "outside", root / ".tye");
        Check(!tye::editor::SaveProjectPreview(layout.c_str(), pixels.data(), 2, 2, 12) &&
            fs::is_empty(root / "outside"), "preview refuses a symlink cache directory");
        fs::remove_all(root);
        std::cout << "project_preview=ok atomic_replace=ok failure_preserves=ok hub_opt_out=ok\n";
    }
}
