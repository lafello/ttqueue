#include "VideoPost.h"

// Returns just the filename from a full Windows path
// e.g. "C:\Videos\clip.mp4" -> "clip.mp4"
std::string TikTokPost::getFilename() const {
    size_t pos = filePath.find_last_of("/\\");
    if (pos == std::string::npos)
        return filePath;
    return filePath.substr(pos + 1);
}
