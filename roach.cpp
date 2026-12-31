
#include <graphics.h>
#include <math.h>
#include <stdlib.h>
#include <time.h>
#include <windows.h>
#include <gdiplus.h>
#include <array>
#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
// ------------------------- 可调参数 -------------------------
static int W = 1200;           // 运行时由 main() 赋值为屏幕尺寸
static int H =  900;
#define N          15          // 蟑螂数量
#define R          62.0        // 体长尺度
#define PI_ 3.14159265358979323846

struct Antenna {
    double phase, rate;
    float length, slope;
};

struct Point {
    double x, y;
};

struct Foot {
    Point planted;
    Point drawn;
    Point landing;
    bool swinging;
};

struct Roach {
    double x, y;
    double v, t, heading;
    double stride, modeTime, cruiseSpeed, pace, scale;
    double fleeTime, fleeHeading, turnVelocity;
    std::array<Antenna, 2> antennae;
    std::array<Foot, 6> feet;
};

static Roach bugs[N];
static constexpr double spriteWidth = R * 1.85;
static constexpr int layerColumns = 3, layerRows = 3;
static constexpr int frameWidth = 444, frameHeight = 265;
static constexpr double originX = -161.2, originY = -132.5;
static constexpr double padX = 32, padY = 16;
// The source-space roots and tips match the paths used to extract the photo layers.
struct Leg {
    double rootY, tipX, tipY;
    int x, y, w, h;
};
static constexpr std::array<Leg, 6> legs{{
    {64, 16, 5, 34, 16, 137, 64},
    {62, 110, 1, 128, 16, 92, 62},
    {70, 192, 9, 210, 16, 52, 70},
    {128, 18, 181, 36, 145, 135, 66},
    {134, 104, 173, 122, 151, 94, 52},
    {130, 198, 180, 213, 147, 48, 63},
}};
static constexpr int antennaFrames = 32, antennaWidth = 118, antennaHeight = 199;
// Antenna tile origin in the padded gait tile: (266 + 32, 64 + 16).
static constexpr float antennaX = 298.0f, antennaY = 80.0f;
static constexpr float antennaRootX = 302.0f;
static constexpr std::array<double, 2> antennaRates{1.31, 1.73};
static constexpr double artWidth = 380.0;
static constexpr double strideLength = spriteWidth * 100.0 / artWidth;
static constexpr double stance = 0.56, turnRate = 6.0;
static constexpr double fleeRadius = 118.0;
static double nowSec() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}
static double rnd(double a, double b) { return a + (b - a) * (double)rand() / RAND_MAX; }
static double clampd(double v, double a, double b) { return v < a ? a : (v > b ? b : v); }

static Point footWorld(const Roach& b, const Leg& leg, double lead, double yaw = 0.0) {
    const double s = spriteWidth * b.scale / artWidth;
    const double x = (originX + padX + leg.tipX) * s;
    const double y = (originY + padY + leg.tipY) * s;
    const double c = cos(b.t + yaw), sn = sin(b.t + yaw);
    return {b.x + lead * cos(b.t + yaw * 0.5) + c * x - sn * y,
            b.y + lead * sin(b.t + yaw * 0.5) + sn * x + c * y};
}

static void updateFeet(Roach& b, double oldStride, double advance) {
    b.stride = fmod(oldStride + advance, 1.0);
    const double reach = strideLength * b.scale * stance * 0.5;
    for (size_t i = 0; i < legs.size(); ++i) {
        auto& foot = b.feet[i];
        const double offset = i % 2 ? 0.5 : 0.0;
        const double previous = fmod(oldStride + offset, 1.0);
        const double phase = fmod(b.stride + offset, 1.0);
        const bool touchdown = phase < previous;
        const bool inSwing = phase >= stance;
        // Pick the next contact once, leading the body's motion through the swing.
        if ((inSwing || touchdown) && !foot.swinging) {
            const double travelRate = b.v + 36.0 * b.scale * fabs(b.turnVelocity);
            const double horizon = strideLength * b.scale * (1.0 - stance) / (travelRate + 40.0);
            const double yaw = clampd(b.turnVelocity * horizon, -0.3, 0.3);
            foot.landing = footWorld(b, legs[i], reach + b.v * horizon, yaw);
        }
        if (touchdown) foot.planted = foot.landing;
        foot.swinging = inSwing;
        foot.drawn = foot.planted;
        if (inSwing) {
            const double u = (phase - stance) / (1.0 - stance);
            // Ease both the forward swing and lift to rest at contact.
            const double mix = u * u * u * (10.0 + u * (-15.0 + 6.0 * u));
            const double arc = sin(PI_ * u);
            const double lift = arc * arc * 3.0 * b.scale;
            const double inward = i < 3 ? lift : -lift;
            foot.drawn.x += (foot.landing.x - foot.planted.x) * mix - sin(b.t) * inward;
            foot.drawn.y += (foot.landing.y - foot.planted.y) * mix + cos(b.t) * inward;
        }
    }
}

// Photo: CDC Public Health Image Library, ID 6319 (public domain).
// https://wwwn.cdc.gov/phil/Details.aspx?pid=6319
// The PNG is cropped, rotated and background-keyed from the original photograph.
class PhotoOverlay {
    ULONG_PTR token = 0;
    HDC dc = nullptr;
    HBITMAP dib = nullptr;
    HGDIOBJ previous = nullptr;
    std::unique_ptr<Gdiplus::Bitmap> canvas;
    static constexpr int lightLevels = 20;
    struct LitImage {
        std::array<std::unique_ptr<Gdiplus::Bitmap>, lightLevels + 1> variants;
        float u0, v0, u1, v1;

        bool load(Gdiplus::Bitmap& atlas, int x, int y, int w, int h) {
            auto tile = std::unique_ptr<Gdiplus::Bitmap>(atlas.Clone(x, y, w, h, PixelFormat32bppPARGB));
            if (!tile || tile->GetLastStatus() != Gdiplus::Ok) return false;
            Gdiplus::Rect rect(0, 0, w, h);
            Gdiplus::BitmapData data{};
            if (tile->LockBits(&rect, Gdiplus::ImageLockModeRead, PixelFormat32bppPARGB, &data) != Gdiplus::Ok)
                return false;
            int left = w, top = h, right = 0, bottom = 0;
            for (int row = 0; row < h; ++row) {
                const auto* p = static_cast<const BYTE*>(data.Scan0) + row * data.Stride;
                for (int col = 0; col < w; ++col) {
                    if (!p[col * 4 + 3]) continue;
                    if (col < left) left = col;
                    if (row < top) top = row;
                    if (col + 1 > right) right = col + 1;
                    if (row + 1 > bottom) bottom = row + 1;
                }
            }
            tile->UnlockBits(&data);
            if (left >= right || top >= bottom) return false;
            // Keep transparent padding for filtered edges, and map the crop onto the original quad.
            left = left > 2 ? left - 2 : 0;
            top = top > 2 ? top - 2 : 0;
            right = right + 2 < w ? right + 2 : w;
            bottom = bottom + 2 < h ? bottom + 2 : h;
            u0 = static_cast<float>(left) / w; v0 = static_cast<float>(top) / h;
            u1 = static_cast<float>(right) / w; v1 = static_cast<float>(bottom) / h;
            rect = Gdiplus::Rect(0, 0, right - left, bottom - top);
            for (int i = 0; i <= lightLevels; ++i) {
                auto image = std::unique_ptr<Gdiplus::Bitmap>(tile->Clone(left, top, rect.Width, rect.Height, PixelFormat32bppPARGB));
                if (!image || image->GetLastStatus() != Gdiplus::Ok) return false;
                if (i != lightLevels) {
                    if (image->LockBits(&rect, Gdiplus::ImageLockModeRead | Gdiplus::ImageLockModeWrite,
                                        PixelFormat32bppPARGB, &data) != Gdiplus::Ok) return false;
                    const unsigned gain = static_cast<unsigned>((0.44 + 0.56 * i / lightLevels) * 256 + 0.5);
                    for (int row = 0; row < rect.Height; ++row) {
                        auto* p = static_cast<BYTE*>(data.Scan0) + row * data.Stride;
                        for (int col = 0; col < rect.Width; ++col, p += 4)
                            for (int channel = 0; channel < 3; ++channel)
                                p[channel] = static_cast<BYTE>((p[channel] * gain + 128) >> 8);
                    }
                    if (image->UnlockBits(&data) != Gdiplus::Ok) return false;
                }
                variants[i] = std::move(image);
            }
            return true;
        }

        void draw(Gdiplus::Graphics& g, const Gdiplus::PointF* corners, int level) const {
            const auto at = [&](float u, float v) {
                return Gdiplus::PointF(corners[0].X + u * (corners[1].X - corners[0].X) + v * (corners[2].X - corners[0].X),
                                       corners[0].Y + u * (corners[1].Y - corners[0].Y) + v * (corners[2].Y - corners[0].Y));
            };
            const Gdiplus::PointF cropped[]{at(u0, v0), at(u1, v0), at(u0, v1)};
            g.DrawImage(variants[level].get(), cropped, 3);
        }
    };
    LitImage body;
    std::array<LitImage, legs.size()> legImages;
    std::array<std::array<LitImage, antennaFrames>, 2> antennae;
    HDC lightDC = nullptr;
    HBITMAP lightBitmap = nullptr;
    HGDIOBJ oldLightBitmap = nullptr;
    BYTE* lightPixels = nullptr;
    static constexpr int lightWidth = 96, lightHeight = 54;
    std::array<float, N> lightGain{}, targetGain{};
    std::array<BYTE, lightWidth * lightHeight> luminance{};
    std::mutex lightingMutex;
    bool hasLightSample = false;
    HANDLE stopLighting = nullptr;
    std::thread lightingThread;
    double lastDraw = -1.0;

    void sampleLighting() {
        std::array<BYTE, lightWidth * lightHeight> sample;
        do {
            const HDC screen = GetDC(nullptr);
            if (!screen) continue;
            // Omit CAPTUREBLT so the layered sprites do not shade themselves.
            const BOOL sampled = StretchBlt(lightDC, 0, 0, lightWidth, lightHeight,
                                             screen, 0, 0, W, H, SRCCOPY);
            ReleaseDC(nullptr, screen);
            if (!sampled) continue;
            GdiFlush();
            for (size_t i = 0; i < sample.size(); ++i) {
                const BYTE* p = lightPixels + i * 4;
                sample[i] = static_cast<BYTE>((54 * p[2] + 183 * p[1] + 19 * p[0] + 128) >> 8);
            }
            std::lock_guard<std::mutex> lock(lightingMutex);
            luminance = sample;
            hasLightSample = true;
        } while (WaitForSingleObject(stopLighting, 125) == WAIT_TIMEOUT);
    }

    void updateLighting(double now) {
        {
            const std::unique_lock<std::mutex> lock(lightingMutex, std::try_to_lock);
            if (lock.owns_lock() && hasLightSample) {
                for (int i = 0; i < N; ++i) {
                    const int x = static_cast<int>(clampd(bugs[i].x * lightWidth / W, 1, lightWidth - 2));
                    const int y = static_cast<int>(clampd(bugs[i].y * lightHeight / H, 1, lightHeight - 2));
                    int sum = 0;
                    for (int dy = -1; dy <= 1; ++dy)
                        for (int dx = -1; dx <= 1; ++dx)
                            sum += luminance[(y + dy) * lightWidth + x + dx];
                    const double level = clampd((sum / 9.0 - 12.0) / 158.0, 0.0, 1.0);
                    targetGain[i] = static_cast<float>(0.44 + 0.56 * level * (2.0 - level));
                }
            }
        }
        const float blend = lastDraw < 0.0 ? 1.0f : static_cast<float>(1.0 - exp(-(now - lastDraw) * 7.0));
        lastDraw = now;
        for (int i = 0; i < N; ++i) lightGain[i] += (targetGain[i] - lightGain[i]) * blend;
    }

public:
    ~PhotoOverlay() {
        if (lightingThread.joinable()) {
            SetEvent(stopLighting);
            lightingThread.join();
        }
        if (stopLighting) CloseHandle(stopLighting);
        if (oldLightBitmap) SelectObject(lightDC, oldLightBitmap);
        if (lightBitmap) DeleteObject(lightBitmap);
        if (lightDC) DeleteDC(lightDC);
        canvas.reset();
        for (auto& variant : body.variants) variant.reset();
        for (auto& image : legImages)
            for (auto& variant : image.variants) variant.reset();
        for (auto& side : antennae)
            for (auto& frame : side)
                for (auto& variant : frame.variants) variant.reset();
        if (previous) SelectObject(dc, previous);
        if (dib) DeleteObject(dib);
        if (dc) DeleteDC(dc);
        if (token) Gdiplus::GdiplusShutdown(token);
    }

    bool init() {
        Gdiplus::GdiplusStartupInput input;
        if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok) return false;
        wchar_t exe[MAX_PATH];
        const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        if (!length || length >= MAX_PATH) return false;
        const auto directory = std::filesystem::path(exe).parent_path();
        Gdiplus::Bitmap atlas((directory / L"roach-layers.png").c_str());
        if (atlas.GetLastStatus() != Gdiplus::Ok || atlas.GetWidth() != frameWidth * layerColumns ||
            atlas.GetHeight() != frameHeight * layerRows) return false;
        if (!body.load(atlas, 0, 0, frameWidth, frameHeight)) return false;
        for (int i = 0; i < static_cast<int>(legs.size()); ++i) {
            const auto& leg = legs[i];
            const int tile = i + 1;
            if (!legImages[i].load(atlas, tile % layerColumns * frameWidth + leg.x,
                                   tile / layerColumns * frameHeight + leg.y, leg.w, leg.h)) return false;
        }

        const auto antennaPath = directory / L"roach-antennae.png";
        Gdiplus::Bitmap antennaAtlas(antennaPath.c_str());
        if (antennaAtlas.GetLastStatus() != Gdiplus::Ok ||
            antennaAtlas.GetWidth() != antennaWidth * antennaFrames ||
            antennaAtlas.GetHeight() != antennaHeight * antennae.size()) return false;
        for (size_t side = 0; side < antennae.size(); ++side) {
            for (int i = 0; i < antennaFrames; ++i) {
                if (!antennae[side][i].load(antennaAtlas, i * antennaWidth,
                                           static_cast<int>(side) * antennaHeight, antennaWidth, antennaHeight)) return false;
            }
        }

        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = W;
        info.bmiHeader.biHeight = -H;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* pixels = nullptr;
        dc = CreateCompatibleDC(nullptr);
        if (!dc) return false;
        dib = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        if (!dib) return false;
        previous = SelectObject(dc, dib);
        if (!previous) return false;
        canvas = std::make_unique<Gdiplus::Bitmap>(W, H, W * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(pixels));
        targetGain.fill(1.0f);
        lightGain.fill(1.0f);
        info.bmiHeader.biWidth = lightWidth;
        info.bmiHeader.biHeight = -lightHeight;
        lightDC = CreateCompatibleDC(nullptr);
        if (lightDC) {
            void* samples = nullptr;
            lightBitmap = CreateDIBSection(lightDC, &info, DIB_RGB_COLORS, &samples, nullptr, 0);
            if (lightBitmap) {
                oldLightBitmap = SelectObject(lightDC, lightBitmap);
                if (oldLightBitmap) lightPixels = static_cast<BYTE*>(samples);
            }
            SetStretchBltMode(lightDC, COLORONCOLOR);
        }
        if (canvas->GetLastStatus() != Gdiplus::Ok) return false;
        if (lightPixels) {
            stopLighting = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (stopLighting) lightingThread = std::thread(&PhotoOverlay::sampleLighting, this);
        }
        return true;
    }

    bool draw(HWND hwnd) {
        updateLighting(nowSec());
        {
            Gdiplus::Graphics g(canvas.get());
            g.Clear(Gdiplus::Color(0, 0, 0, 0));
            g.SetInterpolationMode(Gdiplus::InterpolationModeBilinear);
            for (int bug = 0; bug < N; ++bug) {
                const auto& b = bugs[bug];
                const int level = static_cast<int>(clampd((lightGain[bug] - 0.44) / 0.56, 0.0, 1.0) * lightLevels + 0.5);
                const float scale = static_cast<float>(spriteWidth * b.scale / artWidth);
                g.ResetTransform();
                g.TranslateTransform(static_cast<float>(b.x), static_cast<float>(b.y));
                g.RotateTransform(static_cast<float>(b.t * 180.0 / PI_));
                const double c = cos(b.t), sn = sin(b.t);
                for (size_t i = 0; i < legs.size(); ++i) {
                    const auto& leg = legs[i];
                    const auto foot = b.feet[i].drawn;
                    const double dx = foot.x - b.x, dy = foot.y - b.y;
                    const double shiftX = (c * dx + sn * dy) / scale - (originX + padX + leg.tipX);
                    const double shiftY = (c * dy - sn * dx) / scale - (originY + padY + leg.tipY);
                    // Map the photographed tip onto the world-space foot while keeping its root line fixed.
                    const auto corner = [&](double x, double y) {
                        const double weight = (y - padY - leg.rootY) / (leg.tipY - leg.rootY);
                        return Gdiplus::PointF(static_cast<float>((originX + x + weight * shiftX) * scale),
                                               static_cast<float>((originY + y + weight * shiftY) * scale));
                    };
                    const Gdiplus::PointF corners[]{corner(leg.x, leg.y), corner(leg.x + leg.w, leg.y),
                                                   corner(leg.x, leg.y + leg.h)};
                    legImages[i].draw(g, corners, level);
                }
                for (size_t side = 0; side < antennae.size(); ++side) {
                    const auto& a = b.antennae[side];
                    const auto pose = static_cast<size_t>(a.phase * antennaFrames);
                    // Stretch and tilt relative to the attachment, not the tile edge.
                    constexpr float left = antennaX - antennaRootX, right = left + antennaWidth;
                    const float x = static_cast<float>(originX) + antennaRootX;
                    const float y = static_cast<float>(originY) + antennaY;
                    const Gdiplus::PointF corners[] = {
                        {(x + left * a.length) * scale, (y + left * a.slope) * scale},
                        {(x + right * a.length) * scale, (y + right * a.slope) * scale},
                        {(x + left * a.length) * scale, (y + antennaHeight + left * a.slope) * scale},
                    };
                    antennae[side][pose].draw(g, corners, level);
                }
                const Gdiplus::PointF bodyCorners[]{
                    {static_cast<float>(originX) * scale, static_cast<float>(originY) * scale},
                    {static_cast<float>(originX + frameWidth) * scale, static_cast<float>(originY) * scale},
                    {static_cast<float>(originX) * scale, static_cast<float>(originY + frameHeight) * scale},
                };
                body.draw(g, bodyCorners, level);
            }
        }
        POINT origin{};
        SIZE size{W, H};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        return UpdateLayeredWindow(hwnd, nullptr, &origin, &size, dc, &origin, 0, &blend, ULW_ALPHA) != FALSE;
    }
};
// ------------------------- 运动更新 -------------------------
static void setPace(Roach& b, int mode) {
    if (mode == 0) {
        b.cruiseSpeed = 0.0;
        b.modeTime = rnd(1.2, 4.6);
    } else if (mode == 1) {
        b.cruiseSpeed = b.pace * rnd(28.0, 60.0);
        b.modeTime = rnd(1.0, 3.5);
    } else {
        b.cruiseSpeed = b.pace * rnd(100.0, 155.0);
        b.modeTime = rnd(0.55, 1.65);
    }
}

static double escapeHeading(const Roach& b, Point cursor, double margin) {
    const double dx = b.x - cursor.x, dy = b.y - cursor.y;
    const double away = hypot(dx, dy) > 0.5 ? atan2(dy, dx) : b.t;
    double best = -1e9, heading = away;
    // Try directions that have room ahead, including tangents along the edge.
    for (int i = 0; i < 16; ++i) {
        const double angle = away + i * (2 * PI_ / 16);
        const double x = b.x + 38.0 * cos(angle), y = b.y + 38.0 * sin(angle);
        if (x < margin - 1e-6 || x > W - margin + 1e-6 ||
            y < margin - 1e-6 || y > H - margin + 1e-6) continue;
        const double score = cos(angle - away) + 0.16 * cos(angle - b.t);
        if (score > best) {
            best = score;
            heading = angle;
        }
    }
    return heading;
}

static void update(double dt, const Point* cursor) {
    const double margin = R * 1.45;
    std::array<Point, N> previous;
    std::array<double, N> turns, pushFactors;
    for (int i = 0; i < N; ++i) {
        auto& b = bugs[i];
        previous[i] = {b.x, b.y};
        for (auto& a : b.antennae) a.phase = fmod(a.phase + a.rate * dt, 1.0);
        const bool threatened = cursor && hypot(b.x - cursor->x, b.y - cursor->y) <= fleeRadius * b.scale;
        if (threatened) {
            b.fleeTime = 0.50;
            b.fleeHeading = escapeHeading(b, *cursor, margin);
        } else {
            b.fleeTime -= dt;
        }
        const bool fleeing = b.fleeTime > 0.0;
        if (!fleeing) {
            b.modeTime -= dt;
            if (b.modeTime <= 0.0) {
                const double choice = rnd(0.0, 1.0);
                setPace(b, choice < 0.36 ? 0 : choice < 0.78 ? 1 : 2);
                b.heading += rnd(-0.85, 0.85);
            }
        }

        double heading = fleeing ? b.fleeHeading : b.heading;
        if (!threatened) {
            double hx = cos(heading), hy = sin(heading);
            const double look = 22.0 + 0.24 * b.v;
            if (b.x + hx * look < margin || b.x + hx * look > W - margin) hx = -hx;
            if (b.y + hy * look < margin || b.y + hy * look > H - margin) hy = -hy;
            heading = atan2(hy, hx);
            if (fleeing) b.fleeHeading = heading;
            else b.heading = heading;
        }
        double angleLeft = remainder(heading - b.t, 2 * PI_);
        // A nearly opposite target should not switch the pivot direction mid-step.
        if (fabs(angleLeft) > 2.8 && angleLeft * b.turnVelocity < 0.0)
            angleLeft -= copysign(2 * PI_, angleLeft);
        const double alignment = clampd(cos(angleLeft), 0.0, 1.0);
        const double speed = fleeing ? b.pace * (12.0 + 225.0 * alignment * alignment) : b.cruiseSpeed;
        b.v += (speed - b.v) * (1.0 - exp(-dt * (fleeing ? 13.0 : 16.0)));
        if (speed == 0.0 && b.v < 2.0) b.v = 0.0;
        const double limit = b.v > 0.0 ? (fleeing ? 9.5 : turnRate) : 0.0;
        const double targetTurn = clampd(angleLeft * 9.0, -limit, limit);
        const double turnBlend = 1.0 - exp(-dt * 22.0);
        const double oldTurn = b.turnVelocity;
        b.turnVelocity += (targetTurn - b.turnVelocity) * turnBlend;
        if (limit == 0.0) b.turnVelocity = 0.0;
        turns[i] = limit > 0.0 ? (oldTurn + b.turnVelocity) * 0.5 * dt : 0.0;
        const double travelAngle = remainder(b.t + turns[i] * 0.5, 2 * PI_);
        b.t = remainder(b.t + turns[i], 2 * PI_);
        // Two alternating tripods: slow at contact, push hardest midway through support.
        // Average the pulse across the tick so its strength is independent of frame rate.
        const double stride = strideLength * b.scale;
        const double phaseStep = (b.v * dt + 36.0 * b.scale * fabs(turns[i])) / stride;
        const double angle = 4.0 * PI_ * b.stride;
        const double halfArc = 2.0 * PI_ * phaseStep;
        const double average = halfArc > 1e-6 ? sin(halfArc) / halfArc : 1.0;
        const double strength = 0.07 * clampd((b.v - 60.0) / 120.0, 0.0, 1.0);
        const double push = 1.0 - strength * cos(angle + halfArc) * average;
        pushFactors[i] = push;
        const double travel = b.v * dt * push;
        b.x = clampd(b.x + travel * cos(travelAngle), margin, W - margin);
        b.y = clampd(b.y + travel * sin(travelAngle), margin, H - margin);
    }
    const double minDistance = R * 0.63;
    for (int i = 0; i < N; ++i) {
        for (int j = i + 1; j < N; ++j) {
            const double dx = bugs[j].x - bugs[i].x;
            const double dy = bugs[j].y - bugs[i].y;
            const double distance = hypot(dx, dy);
            if (distance >= minDistance || distance < 1e-6) continue;
            const bool movingI = bugs[i].v > 0.0, movingJ = bugs[j].v > 0.0;
            if (!movingI && !movingJ) continue;
            const double push = (minDistance - distance) * clampd(dt * 16.0, 0.0, 1.0) / distance;
            if (movingI) {
                const double share = movingJ ? 0.5 : 1.0;
                bugs[i].x = clampd(bugs[i].x - dx * push * share, margin, W - margin);
                bugs[i].y = clampd(bugs[i].y - dy * push * share, margin, H - margin);
            }
            if (movingJ) {
                const double share = movingI ? 0.5 : 1.0;
                bugs[j].x = clampd(bugs[j].x + dx * push * share, margin, W - margin);
                bugs[j].y = clampd(bugs[j].y + dy * push * share, margin, H - margin);
            }
        }
    }
    for (int i = 0; i < N; ++i) {
        auto& b = bugs[i];
        const double distance = hypot(b.x - previous[i].x, b.y - previous[i].y);
        // The pulse changes speed within a step, not the step clock itself.
        double step = (distance / pushFactors[i] + 36.0 * b.scale * fabs(turns[i])) / (strideLength * b.scale);
        if (step == 0.0 && b.v == 0.0) {
            // Finish the airborne tripod's step without lifting the other one.
            const double cycle = fmod(b.stride, 0.5);
            if (cycle >= stance - 0.5) {
                const double boundary = b.stride < 0.5 ? 0.5 : 1.0;
                step = clampd(boundary - b.stride, 0.0, dt * 3.5);
            }
        }
        updateFeet(b, b.stride, clampd(step, 0.0, 0.49));
    }
}
int main() {
    srand((unsigned)time(nullptr));
    W = GetSystemMetrics(SM_CXSCREEN);
    H = GetSystemMetrics(SM_CYSCREEN);
    PhotoOverlay overlay;
    if (!overlay.init()) {
        MessageBoxW(nullptr, L"Cannot initialize the photo overlay. Check roach-layers.png and roach-antennae.png next to roach.exe.",
                    L"Roach Photo", MB_OK | MB_ICONERROR);
        return 1;
    }

    initgraph(W, H);
    HWND hwnd = GetHWnd();
    SetWindowTextW(hwnd, L"\u87d1\u8782\u5b9e\u62cd");
    SetWindowLong(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
    SetWindowLong(hwnd, GWL_EXSTYLE, GetWindowLong(hwnd, GWL_EXSTYLE) | WS_EX_LAYERED);
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, W, H, SWP_FRAMECHANGED);
    constexpr double margin = R * 1.45;
    for (int i = 0; i < N; ++i) {
        auto& b = bugs[i];
        b.x = rnd(margin, W - margin);
        b.y = rnd(margin, H - margin);
        b.heading = b.t = rnd(-PI_, PI_);
        b.pace = rnd(0.85, 1.16);
        setPace(b, i % 3);
        b.v = b.cruiseSpeed;
        b.stride = b.v > 0.0 ? rnd(0.0, 0.999) : 0.0;
        b.scale = rnd(0.9, 1.12);
        for (size_t i = 0; i < legs.size(); ++i) {
            const double phase = fmod(b.stride + (i % 2 ? 0.5 : 0.0), 1.0);
            const double lead = (stance * 0.5 - clampd(phase, 0.0, stance)) * strideLength * b.scale;
            b.feet[i].planted = footWorld(b, legs[i], lead);
        }
        updateFeet(b, b.stride, 0.0);
        for (size_t side = 0; side < b.antennae.size(); ++side) {
            b.antennae[side] = {rnd(0.0, 0.999), antennaRates[side] * rnd(0.76, 1.24),
                                static_cast<float>(rnd(0.88, 1.12)),
                                static_cast<float>(rnd(-0.12, 0.12))};
        }
    }

    constexpr double frameInterval = 1.0 / 60.0;
    using CreateTimerEx = HANDLE (WINAPI*)(LPSECURITY_ATTRIBUTES, LPCWSTR, DWORD, DWORD);
    const auto createTimerEx = reinterpret_cast<CreateTimerEx>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "CreateWaitableTimerExW"));
    constexpr DWORD highResolutionTimer = 0x00000002;
    const HANDLE frameTimer = createTimerEx
        ? createTimerEx(nullptr, nullptr, highResolutionTimer, TIMER_ALL_ACCESS) : nullptr;
    double last = nowSec();
    int result = 0;
    for (;;) {
        ExMessage msg;
        bool quit = false;
        while (peekmessage(&msg, EM_KEY, true)) {
            if (msg.message == WM_KEYDOWN && msg.vkcode == VK_ESCAPE) {
                quit = true;
                break;
            }
        }
        if (quit || !IsWindow(hwnd)) break;
        const double now = nowSec();
        POINT screenCursor;
        const bool hasCursor = GetCursorPos(&screenCursor) != FALSE;
        const Point cursor = hasCursor ? Point{static_cast<double>(screenCursor.x),
                                               static_cast<double>(screenCursor.y)} : Point{};
        double remaining = clampd(now - last, 0.0, 0.05);
        while (remaining > 0.0) {
            const double tick = clampd(remaining, 0.0, 0.008);
            update(tick, hasCursor ? &cursor : nullptr);
            remaining -= tick;
        }
        last = now;
        if (!overlay.draw(hwnd)) {
            result = 1;
            break;
        }
        const double remainingFrame = frameInterval - (nowSec() - now);
        if (remainingFrame > 0.0) {
            LARGE_INTEGER due{};
            due.QuadPart = -static_cast<LONGLONG>(ceil(remainingFrame * 10000000.0));
            if (frameTimer && SetWaitableTimer(frameTimer, &due, 0, nullptr, nullptr, FALSE))
                WaitForSingleObject(frameTimer, INFINITE);
            else
                Sleep(static_cast<DWORD>(ceil(remainingFrame * 1000.0)));
        }
    }
    if (frameTimer) CloseHandle(frameTimer);
    closegraph();
    return result;
}