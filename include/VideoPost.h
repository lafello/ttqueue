#pragma once
#include <string>

// Abstract base class - cannot be created directly, must be inherited
class VideoPost {
public:
    std::string filePath;
    std::string caption;
    std::string status;

    VideoPost(std::string path, std::string cap)
        : filePath(path), caption(cap), status("Pending") {}

    virtual std::string getType() const = 0; // pure virtual — makes this abstract
    virtual ~VideoPost() = default;
};

// Derived class - a TikTok post with extra metadata fields
class TikTokPost : public VideoPost {
public:
    // Metadata read by ffprobe
    std::string duration;
    std::string resolution;
    std::string fps;
    std::string codec;
    std::string fileSize;
    std::string audioCodec;

    // UI state
    bool expanded   = false;
    bool metaReady  = false;
    bool thumbReady = false;
    unsigned int thumbTex = 0;

    TikTokPost(std::string path, std::string cap)
        : VideoPost(path, cap) {}

    std::string getType() const override { return "TikTok"; }

    // Returns just the filename, not the full path
    std::string getFilename() const;
};
