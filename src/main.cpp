#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "imgui_impl_opengl3_loader.h"
#include <GLFW/glfw3.h>
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include "VideoPost.h"

#include <vector>
#include <string>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <mutex>
#include <filesystem>

namespace fs = std::filesystem;

// ── Global list of posts (STL vector) ────────────────────────────────────────
std::vector<TikTokPost> posts;
std::mutex postsMutex;

// ── Run a command and return its output ─────────────────────────────────────
// Uses CreateProcess so it works even when PATH is not set (e.g. inside CLion)
std::string runCommand(const std::string& cmd) {
    // Set up a pipe to read the command output
    HANDLE hRead, hWrite;
    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) return "";

    // Open NUL device to discard stderr (equivalent to 2>NUL in cmd)
    HANDLE hNul = CreateFileA("NUL", GENERIC_WRITE, FILE_SHARE_WRITE,
                              &sa, OPEN_EXISTING, 0, nullptr);

    STARTUPINFOA si = {};
    si.cb          = sizeof(si);
    si.dwFlags     = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.hStdOutput  = hWrite;
    si.hStdError   = hNul;   // discard stderr so it doesn't pollute our output
    si.wShowWindow = SW_HIDE; // hide any console window

    PROCESS_INFORMATION pi = {};
    std::string cmdCopy = cmd; // CreateProcess needs a non-const char*
    bool ok = CreateProcessA(nullptr, cmdCopy.data(), nullptr, nullptr,
                             TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(hWrite); // close write end so ReadFile knows when output ends
    CloseHandle(hNul);

    if (!ok) { CloseHandle(hRead); return ""; }

    // Read all output from the pipe
    std::string result;
    char buf[256];
    DWORD bytesRead;
    while (ReadFile(hRead, buf, sizeof(buf) - 1, &bytesRead, nullptr) && bytesRead > 0) {
        buf[bytesRead] = '\0';
        result += buf;
    }
    CloseHandle(hRead);
    WaitForSingleObject(pi.hProcess, INFINITE);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);

    // Remove trailing newline/carriage return
    while (!result.empty() && (result.back() == '\n' || result.back() == '\r'))
        result.pop_back();
    return result;
}

// ── Find ffmpeg/ffprobe — tries common install folders then falls back to PATH ─
std::string findTool(const std::string& name) {
    std::vector<std::string> candidates = {
        "C:\\ffmpeg\\bin\\" + name,
        "C:\\ffmpeg\\" + name,
        "C:\\Program Files\\ffmpeg\\bin\\" + name,
        "C:\\tools\\ffmpeg\\bin\\" + name,
        name
    };
    for (const std::string& p : candidates) {
        std::string exe = p + ".exe";
        if (GetFileAttributesA(exe.c_str()) != INVALID_FILE_ATTRIBUTES)
            return "\"" + exe + "\"";
    }
    return name; // hope it is in PATH
}

// ── Ask ffprobe for one piece of metadata ────────────────────────────────────
std::string getMetaField(const std::string& path, const std::string& stream,
                         const std::string& entry) {
    static std::string ffprobe = findTool("ffprobe");
    std::string cmd = ffprobe + " -v error -select_streams " + stream +
                      " -show_entries " + entry +
                      " -of default=noprint_wrappers=1:nokey=1 \"" + path + "\"";
    return runCommand(cmd);
}

// ── Get the temp folder path for thumbnail files ──────────────────────────────
std::string getTempPath(const std::string& videoPath) {
    const char* tmp = getenv("TEMP");
    std::string folder = tmp ? tmp : "C:\\Temp";
    // Use a hash of the path so each video gets a unique thumbnail file
    return folder + "\\tktq_" + std::to_string(std::hash<std::string>{}(videoPath)) + ".jpg";
}

// ── Fill metadata fields using ffprobe ───────────────────────────────────────
void loadMetadata(TikTokPost& post) {
    // Duration (comes as seconds, e.g. "83.45")
    std::string secs = getMetaField(post.filePath, "v:0", "stream=duration");
    if (!secs.empty()) {
        try {
            int total = (int)std::stod(secs);
            char buf[16];
            snprintf(buf, sizeof(buf), "%02d:%02d:%02d",
                     total / 3600, (total % 3600) / 60, total % 60);
            post.duration = buf;
        } catch (...) {}
    }

    // Width and height
    std::string w = getMetaField(post.filePath, "v:0", "stream=width");
    std::string h = getMetaField(post.filePath, "v:0", "stream=height");
    if (!w.empty() && !h.empty())
        post.resolution = w + "x" + h;

    // FPS comes as a fraction like "30/1" or "2997/100"
    std::string fpsRaw = getMetaField(post.filePath, "v:0", "stream=r_frame_rate");
    size_t slash = fpsRaw.find('/');
    if (slash != std::string::npos) {
        try {
            double num = std::stod(fpsRaw.substr(0, slash));
            double den = std::stod(fpsRaw.substr(slash + 1));
            if (den > 0) {
                char buf[16];
                snprintf(buf, sizeof(buf), "%.2f", num / den);
                post.fps = buf;
            }
        } catch (...) {}
    }

    // Video and audio codec names
    post.codec      = getMetaField(post.filePath, "v:0", "stream=codec_name");
    post.audioCodec = getMetaField(post.filePath, "a:0", "stream=codec_name");

    // File size in MB using std::filesystem
    try {
        long long bytes = (long long)fs::file_size(post.filePath);
        post.fileSize = std::to_string(bytes / (1024 * 1024)) + " MB";
    } catch (...) {}

    std::lock_guard<std::mutex> lock(postsMutex);
    post.metaReady = true;
}

// ── Extract a thumbnail frame using ffmpeg ────────────────────────────────────
void extractThumbnail(TikTokPost& post) {
    std::string thumbPath = getTempPath(post.filePath);
    static std::string ffmpeg = findTool("ffmpeg");
    std::string cmd = ffmpeg + " -y -ss 00:00:03 -i \"" + post.filePath + "\""
                      " -vframes 1 -vf scale=300:-1 -q:v 3 \""
                      + thumbPath + "\"";
    runCommand(cmd);
    post.thumbReady = true;
}

// ── Background thread: load metadata then extract thumbnail ───────────────────
void loadPostData(TikTokPost* post) {
    loadMetadata(*post);
    extractThumbnail(*post);
}

// ── Save the queue to a text file ─────────────────────────────────────────────
void saveQueue(const std::string& path) {
    std::ofstream file(path);
    if (!file.is_open())
        throw std::runtime_error("Could not open file for writing: " + path);
    for (TikTokPost& p : posts)
        file << p.filePath << "|" << p.caption << "|" << p.status << "\n";
}

// ── Load the queue from a text file ──────────────────────────────────────────
void loadQueue(const std::string& path) {
    std::ifstream file(path);
    if (!file.is_open())
        throw std::runtime_error("Could not open file: " + path);
    posts.clear();
    std::string line;
    while (std::getline(file, line)) {
        std::istringstream ss(line);
        std::string fp, cap, st;
        if (std::getline(ss, fp, '|') &&
            std::getline(ss, cap, '|') &&
            std::getline(ss, st)) {
            TikTokPost p(fp, cap);
            p.status = st;
            posts.push_back(p);
        }
    }
}

// ── Input buffers ─────────────────────────────────────────────────────────────
static char pathBuf[512]    = "";
static char captionBuf[256] = "";
static char saveFileBuf[256] = "queue.txt";
static std::string statusMsg = "Ready";

// ── Entry point (WinMain hides the console window) ───────────────────────────
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {

    // Set up GLFW and open a window
    glfwInit();
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    GLFWwindow* window = glfwCreateWindow(920, 660, "TikTok Queue", nullptr, nullptr);
    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);

    // Set up ImGui
    ImGui::CreateContext();
    ImGui_ImplGlfw_InitForOpenGL(window, true);
    ImGui_ImplOpenGL3_Init("#version 330");
    ImGui::GetIO().Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 15.f);
    ImGui::StyleColorsDark();
    ImGui::GetStyle().FrameRounding  = 4.f;
    ImGui::GetStyle().WindowRounding = 6.f;

    // Allow dragging video files onto the window
    glfwSetDropCallback(window, [](GLFWwindow*, int count, const char** paths) {
        for (int i = 0; i < count; i++) {
            TikTokPost p(paths[i], "");
            posts.push_back(p);
            int idx = (int)posts.size() - 1;
            std::thread([idx]() { loadPostData(&posts[idx]); }).detach();
        }
    });

    // ── Main render loop ──────────────────────────────────────────────────────
    while (!glfwWindowShouldClose(window)) {
        glfwPollEvents();

        // Upload thumbnails that finished extracting (must happen on main thread)
        for (TikTokPost& p : posts) {
            if (p.thumbReady && p.thumbTex == 0) {
                std::string thumbPath = getTempPath(p.filePath);
                int w, h, ch;
                unsigned char* data = stbi_load(thumbPath.c_str(), &w, &h, &ch, 4);
                if (data) {
                    unsigned int tex;
                    glGenTextures(1, &tex);
                    glBindTexture(GL_TEXTURE_2D, tex);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0,
                                 GL_RGBA, GL_UNSIGNED_BYTE, data);
                    stbi_image_free(data);
                    p.thumbTex = tex;
                }
            }
        }

        // Start a new ImGui frame
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

        // Full-screen window
        int W, H;
        glfwGetFramebufferSize(window, &W, &H);
        ImGui::SetNextWindowPos({0, 0});
        ImGui::SetNextWindowSize({(float)W, (float)H});
        ImGui::Begin("##root", nullptr,
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
            ImGuiWindowFlags_NoMove     | ImGuiWindowFlags_MenuBar);

        // ── Menu bar ──────────────────────────────────────────────────────────
        if (ImGui::BeginMenuBar()) {
            if (ImGui::BeginMenu("File")) {
                if (ImGui::MenuItem("Save Queue")) {
                    try {
                        saveQueue(saveFileBuf);
                        statusMsg = "Saved to " + std::string(saveFileBuf);
                    } catch (std::exception& e) {
                        statusMsg = "Error: " + std::string(e.what());
                    }
                }
                if (ImGui::MenuItem("Load Queue")) {
                    try {
                        loadQueue(saveFileBuf);
                        for (int i = 0; i < (int)posts.size(); i++) {
                            int idx = i;
                            std::thread([idx]() { loadPostData(&posts[idx]); }).detach();
                        }
                        statusMsg = "Loaded from " + std::string(saveFileBuf);
                    } catch (std::exception& e) {
                        statusMsg = "Error: " + std::string(e.what());
                    }
                }
                ImGui::EndMenu();
            }
            ImGui::EndMenuBar();
        }

        // ── Title ─────────────────────────────────────────────────────────────
        ImGui::TextColored({0.99f, 0.17f, 0.33f, 1.f}, "TikTok");
        ImGui::SameLine();
        ImGui::TextColored({0.25f, 0.85f, 0.84f, 1.f}, "Queue");
        ImGui::SameLine(0, 16);
        ImGui::TextDisabled("(%d videos)", (int)posts.size());
        ImGui::Separator();

        // ── Add video form ────────────────────────────────────────────────────
        ImGui::Text("Video path:");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(460);
        ImGui::InputText("##path", pathBuf, sizeof(pathBuf));
        ImGui::SameLine();
        if (ImGui::Button("Add Video")) {
            if (strlen(pathBuf) > 0) {
                TikTokPost p(pathBuf, captionBuf);
                posts.push_back(p);
                int idx = (int)posts.size() - 1;
                std::thread([idx]() { loadPostData(&posts[idx]); }).detach();
                pathBuf[0] = captionBuf[0] = '\0';
                statusMsg = "Video added";
            }
        }

        ImGui::Text("Caption:  ");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(460);
        ImGui::InputText("##cap", captionBuf, sizeof(captionBuf));
        ImGui::SameLine();
        ImGui::Text("File:");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(140);
        ImGui::InputText("##file", saveFileBuf, sizeof(saveFileBuf));

        ImGui::Spacing();
        ImGui::Separator();

        // ── Scrollable video list ─────────────────────────────────────────────
        ImGui::BeginChild("##list", {0, (float)H - 195}, false);

        int removeIdx = -1;
        int markIdx   = -1;

        for (int i = 0; i < (int)posts.size(); i++) {
            TikTokPost& p = posts[i];
            ImGui::PushID(i);

            // Card
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4{0.15f, 0.15f, 0.18f, 1.f});
            float cardH = (p.expanded && p.metaReady) ? 215.f : 100.f;
            ImGui::BeginChild(("##c" + std::to_string(i)).c_str(),
                {0.f, cardH}, true, ImGuiWindowFlags_NoScrollbar);

            // Thumbnail on the left
            if (p.thumbTex) {
                ImGui::Image((ImTextureID)(intptr_t)p.thumbTex, {120.f, 68.f});
            } else {
                ImDrawList* dl = ImGui::GetWindowDrawList();
                ImVec2 pos = ImGui::GetCursorScreenPos();
                dl->AddRectFilled(pos, {pos.x + 120, pos.y + 68},
                    IM_COL32(30, 30, 40, 255), 4.f);
                dl->AddText({pos.x + 22, pos.y + 28}, IM_COL32(100, 100, 120, 255),
                    p.metaReady ? "No thumb" : "Loading...");
                ImGui::Dummy({120.f, 68.f});
            }

            ImGui::SameLine(0, 12);
            ImGui::BeginGroup();

            // Filename — clicking it opens/closes the metadata table
            if (ImGui::Selectable(p.getFilename().c_str(), false, 0, {0, 0}))
                p.expanded = !p.expanded;

            // Status + quick info badges
            ImVec4 col = (p.status == "Posted")
                ? ImVec4{0.2f, 0.8f, 0.3f, 1.f}
                : ImVec4{0.99f, 0.65f, 0.1f, 1.f};
            ImGui::TextColored(col, "[%s]", p.status.c_str());
            if (p.metaReady) {
                ImGui::SameLine(0, 10); ImGui::TextDisabled("%s", p.duration.c_str());
                ImGui::SameLine(0, 10); ImGui::TextDisabled("%s", p.resolution.c_str());
                ImGui::SameLine(0, 10); ImGui::TextDisabled("%s fps", p.fps.c_str());
            }

            if (!p.caption.empty())
                ImGui::TextColored({0.7f, 0.7f, 0.7f, 1.f}, "%s", p.caption.c_str());

            ImGui::EndGroup();

            // Buttons aligned to the right
            ImGui::SameLine(ImGui::GetWindowWidth() - 200.f);
            ImGui::BeginGroup();
            if (ImGui::SmallButton(p.expanded ? "Hide info" : "Show info"))
                p.expanded = !p.expanded;
            ImGui::SameLine();
            if (ImGui::SmallButton("Mark Posted")) markIdx   = i;
            ImGui::SameLine();
            if (ImGui::SmallButton("Remove"))      removeIdx = i;
            ImGui::EndGroup();

            // Metadata table (shown when expanded)
            if (p.expanded && p.metaReady) {
                ImGui::Separator();
                if (ImGui::BeginTable("##meta", 2,
                    ImGuiTableFlags_BordersInner | ImGuiTableFlags_RowBg)) {
                    ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed, 110.f);
                    ImGui::TableSetupColumn("Value");
                    ImGui::TableHeadersRow();

                    // Helper lambda to add one row
                    auto row = [](const char* key, const std::string& val) {
                        if (val.empty()) return;
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", key);
                        ImGui::TableSetColumnIndex(1); ImGui::Text("%s", val.c_str());
                    };

                    row("Duration",    p.duration);
                    row("Resolution",  p.resolution);
                    row("FPS",         p.fps);
                    row("Video codec", p.codec);
                    row("File size",   p.fileSize);
                    row("Audio codec", p.audioCodec);
                    ImGui::EndTable();
                }
            } else if (p.expanded && !p.metaReady) {
                ImGui::Separator();
                ImGui::TextDisabled("  Loading metadata...");
            }

            ImGui::EndChild();
            ImGui::PopStyleColor();
            ImGui::Spacing();
            ImGui::PopID();
        }

        // Do removes/marks after the loop (never modify a vector while iterating it)
        if (removeIdx >= 0) {
            if (posts[removeIdx].thumbTex)
                glDeleteTextures(1, &posts[removeIdx].thumbTex);
            posts.erase(posts.begin() + removeIdx);
        }
        if (markIdx >= 0)
            posts[markIdx].status = "Posted";

        ImGui::EndChild();

        // ── Status bar ────────────────────────────────────────────────────────
        ImGui::Separator();
        ImGui::TextDisabled("%s", statusMsg.c_str());
        ImGui::SameLine(0, 16);
        // Show which ffprobe is being used — helpful for debugging
        static std::string ffprobeInfo = "ffprobe: " + findTool("ffprobe");
        ImGui::TextDisabled("%s", ffprobeInfo.c_str());
        ImGui::SameLine(ImGui::GetWindowWidth() - 310.f);
        ImGui::TextDisabled("Tip: drag & drop video files onto the window");

        ImGui::End();

        // Render
        ImGui::Render();
        glViewport(0, 0, W, H);
        glClearColor(0.1f, 0.1f, 0.12f, 1.f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        glfwSwapBuffers(window);
    }

    // Clean up
    for (TikTokPost& p : posts)
        if (p.thumbTex) glDeleteTextures(1, &p.thumbTex);
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
}
