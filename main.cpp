#define _WINSOCK_DEPRECATED_NO_WARNINGS
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <cstdint>
#include <vector>
#include <string>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <algorithm>

const int WIDTH = 960;
const int HEIGHT = 540;
const int GAME_PORT = 54322;
const float PI = 3.14159265f;
const float MAP_HALF = 450.0f;

HWND g_hwnd = NULL;
bool isFullscreen = false;
WINDOWPLACEMENT wpPrev = { sizeof(wpPrev) };

bool IsKeyDown(int vk) {
    return (g_hwnd != NULL && GetForegroundWindow() == g_hwnd) && ((GetAsyncKeyState(vk) & 0x8000) != 0);
}

int gameState = 0; // 0 = 3D Cockpit Menu, 1 = 3D Chase, 2 = Match Over, 3 = LAN Lobby
int menuCursor = 0;
bool vsAI = true;
int copDifficulty = 1;
int animFrame = 0;
int shakeTimer = 0;

// --- NETWORKING STATE ---
SOCKET udpSock = INVALID_SOCKET;
int netRole = 0; // 0=Offline, 1=Host (Getaway P1), 2=Client (Police P2)
sockaddr_in peerAddr = {};
bool peerConnected = false;
std::string typedIP = "";
std::string discoveredHostIP = "";
std::string discoveredHostName = "";
DWORD lastDiscoveryTime = 0;
int myPingMs = 10;
int peerPingMs = 12;
DWORD lastPingSent = 0;

#pragma pack(push, 1)
struct NetPacket {
    uint32_t magic;
    uint8_t type;
    float x, z, vx, vz, yaw;
    int hp;
    int cash;
    float cashX, cashZ;
    int pingMs;
    DWORD timestamp;
    uint64_t hostId;
};
#pragma pack(pop)

// Decorative Neon Landmarks around the outside edge (no interior walls to hit!)
struct Vec3 { float x, y, z; };
struct Landmark3D {
    float x, z, w, d, h;
    COLORREF wallColor;
    COLORREF neonColor;
};
std::vector<Landmark3D> outerLandmarks;

struct Car3D {
    float x, z;
    float vx, vz;
    float yaw;
    float steerVisual;
    float lookYaw;
    float nitro;
    int hp;
    bool isPolice;
    bool drifting;
};

Car3D playerCar;
Car3D copCar;
float cashX = 0.0f, cashZ = 180.0f;
int cashCollected = 0;
const int TARGET_CASH = 1000;
std::string winnerText = "";

std::string GetDiffName(int d) {
    if (d == 0) return "ROOKIE";
    if (d == 1) return "PATROL";
    if (d == 2) return "SWAT";
    return "INTERCEPTOR";
}

std::string GetLocalIPString() {
    std::string host(64, 0);
    if (gethostname(host.data(), 64) == 0) {
        addrinfo hints = {}, *res = nullptr;
        hints.ai_family = AF_INET;
        if (getaddrinfo(host.c_str(), nullptr, &hints, &res) == 0 && res) {
            for (addrinfo* p = res; p != nullptr; p = p->ai_next) {
                sockaddr_in* ipv4 = (sockaddr_in*)p->ai_addr;
                std::string ip = inet_ntoa(ipv4->sin_addr);
                if (ip != "127.0.0.1") {
                    freeaddrinfo(res);
                    return ip;
                }
            }
            freeaddrinfo(res);
        }
    }
    return "127.0.0.1";
}

void InitNetwork(bool asHost) {
    if (udpSock != INVALID_SOCKET) {
        closesocket(udpSock);
        udpSock = INVALID_SOCKET;
    }
    udpSock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    u_long nonBlocking = 1;
    ioctlsocket(udpSock, FIONBIO, &nonBlocking);
    BOOL bcast = TRUE;
    setsockopt(udpSock, SOL_SOCKET, SO_BROADCAST, (char*)&bcast, sizeof(bcast));

    sockaddr_in localAddr = {};
    localAddr.sin_family = AF_INET;
    localAddr.sin_addr.s_addr = INADDR_ANY;
    localAddr.sin_port = htons(asHost ? GAME_PORT : 0);
    bind(udpSock, (sockaddr*)&localAddr, sizeof(localAddr));

    netRole = asHost ? 1 : 2;
    peerConnected = false;
    discoveredHostIP = "";
}

void CloseNetwork() {
    if (udpSock != INVALID_SOCKET) {
        closesocket(udpSock);
        udpSock = INVALID_SOCKET;
    }
    netRole = 0;
    peerConnected = false;
}

void SendNetPacket(NetPacket& pkt, const sockaddr_in& dest) {
    if (udpSock == INVALID_SOCKET) return;
    pkt.magic = 0x4E443344;
    sendto(udpSock, (const char*)&pkt, sizeof(NetPacket), 0, (const sockaddr*)&dest, sizeof(dest));
}

void ToggleFullscreen(HWND hwnd) {
    DWORD dwStyle = GetWindowLong(hwnd, GWL_STYLE);
    if (!isFullscreen) {
        MONITORINFO mi = { sizeof(mi) };
        if (GetWindowPlacement(hwnd, &wpPrev) &&
            GetMonitorInfo(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) {
            SetWindowLong(hwnd, GWL_STYLE, dwStyle & ~WS_OVERLAPPEDWINDOW);
            SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            isFullscreen = true;
        }
    } else {
        SetWindowLong(hwnd, GWL_STYLE, dwStyle | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(hwnd, &wpPrev);
        SetWindowPos(hwnd, NULL, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        isFullscreen = false;
    }
}

void BuildOpenArena() {
    outerLandmarks.clear();
    // Scenic skyline towers OUTSIDE the driving zone so the entire arena is 100% open!
    outerLandmarks.push_back({ -540, -320, 90, 90, 170, RGB(22, 28, 44), RGB(0, 245, 212) });
    outerLandmarks.push_back({ -540,  320, 90, 90, 190, RGB(26, 22, 42), RGB(255, 65, 95) });
    outerLandmarks.push_back({  540, -320, 90, 90, 160, RGB(24, 30, 42), RGB(255, 185, 30) });
    outerLandmarks.push_back({  540,  320, 90, 90, 200, RGB(20, 34, 42), RGB(60, 235, 140) });
    outerLandmarks.push_back({    0,  560, 160, 80, 220, RGB(24, 26, 44), RGB(160, 110, 255) });
    outerLandmarks.push_back({    0, -560, 160, 80, 180, RGB(28, 26, 40), RGB(0, 190, 255) });
}

void SpawnNextCash3D() {
    cashX = (float)((rand() % 720) - 360);
    cashZ = (float)((rand() % 720) - 360);
}

void StartChase3D() {
    BuildOpenArena();
    cashCollected = 0;

    playerCar = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 100.0f, 100, false, false };
    copCar = { 0.0f, -130.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 100.0f, 100, true, false };

    SpawnNextCash3D();
    gameState = 1;
}

void DrawBox(HDC hdc, RECT r, COLORREF color) {
    HBRUSH brush = CreateSolidBrush(color);
    FillRect(hdc, &r, brush);
    DeleteObject(brush);
}

void DrawOutlinedRect(HDC hdc, int x1, int y1, int x2, int y2, COLORREF fill, COLORREF border, int w = 2) {
    RECT r = { x1, y1, x2, y2 };
    DrawBox(hdc, r, fill);
    HPEN pen = CreatePen(PS_SOLID, w, border);
    HGDIOBJ oldP = SelectObject(hdc, pen);
    HGDIOBJ oldB = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    Rectangle(hdc, x1, y1, x2, y2);
    SelectObject(hdc, oldB);
    SelectObject(hdc, oldP);
    DeleteObject(pen);
}

void DrawLine(HDC hdc, int x1, int y1, int x2, int y2, int width, COLORREF color) {
    HPEN pen = CreatePen(PS_SOLID, width, color);
    HGDIOBJ oldP = SelectObject(hdc, pen);
    MoveToEx(hdc, x1, y1, NULL);
    LineTo(hdc, x2, y2);
    SelectObject(hdc, oldP);
    DeleteObject(pen);
}

void DrawCircle(HDC hdc, int cx, int cy, int r, COLORREF fill, COLORREF border, int w = 2) {
    HBRUSH brush = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, w, border);
    HGDIOBJ oldB = SelectObject(hdc, brush);
    HGDIOBJ oldP = SelectObject(hdc, pen);
    Ellipse(hdc, cx - r, cy - r, cx + r, cy + r);
    SelectObject(hdc, oldP);
    SelectObject(hdc, oldB);
    DeleteObject(pen);
    DeleteObject(brush);
}

void DrawPoly4(HDC hdc, POINT p0, POINT p1, POINT p2, POINT p3, COLORREF fill, COLORREF border, int w = 1) {
    std::vector<POINT> pts = { p0, p1, p2, p3 };
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pn = CreatePen(PS_SOLID, w, border);
    HGDIOBJ oldB = SelectObject(hdc, br);
    HGDIOBJ oldP = SelectObject(hdc, pn);
    Polygon(hdc, pts.data(), 4);
    SelectObject(hdc, oldP);
    SelectObject(hdc, oldB);
    DeleteObject(pn);
    DeleteObject(br);
}

struct Camera3D {
    float x, y, z;
    float yaw;
};

bool Project3D(const Camera3D& cam, Vec3 worldPt, POINT& outScreen, float& outDepth) {
    float dx = worldPt.x - cam.x;
    float dy = worldPt.y - cam.y;
    float dz = worldPt.z - cam.z;

    float cosY = cos(cam.yaw);
    float sinY = sin(cam.yaw);

    float rx = dx * cosY - dz * sinY;
    float rz = dx * sinY + dz * cosY;

    if (rz <= 2.5f) return false;

    float fov = 460.0f;
    outDepth = rz;
    outScreen.x = (LONG)(WIDTH * 0.5f + (rx * fov) / rz);
    outScreen.y = (LONG)(HEIGHT * 0.44f - (dy * fov) / rz);
    return true;
}

void Draw3DLine(HDC hdc, const Camera3D& cam, Vec3 a, Vec3 b, int width, COLORREF col) {
    float cosY = cos(cam.yaw), sinY = sin(cam.yaw);
    auto toCam = [&](Vec3 p) -> Vec3 {
        float dx = p.x - cam.x, dz = p.z - cam.z;
        return { dx * cosY - dz * sinY, p.y - cam.y, dx * sinY + dz * cosY };
    };
    Vec3 ca = toCam(a), cb = toCam(b);
    if (ca.z <= 2.5f && cb.z <= 2.5f) return;
    if (ca.z <= 2.5f) {
        float t = (2.6f - ca.z) / (cb.z - ca.z);
        ca.x += (cb.x - ca.x) * t; ca.y += (cb.y - ca.y) * t; ca.z = 2.6f;
    } else if (cb.z <= 2.5f) {
        float t = (2.6f - cb.z) / (ca.z - cb.z);
        cb.x += (ca.x - cb.x) * t; cb.y += (ca.y - cb.y) * t; cb.z = 2.6f;
    }
    float fov = 460.0f;
    int sx1 = (int)(WIDTH * 0.5f + (ca.x * fov) / ca.z);
    int sy1 = (int)(HEIGHT * 0.44f - (ca.y * fov) / ca.z);
    int sx2 = (int)(WIDTH * 0.5f + (cb.x * fov) / cb.z);
    int sy2 = (int)(HEIGHT * 0.44f - (cb.y * fov) / cb.z);
    DrawLine(hdc, sx1, sy1, sx2, sy2, width, col);
}

void Draw3DLandmark(HDC hdc, const Camera3D& cam, const Landmark3D& b) {
    float x1 = b.x - b.w * 0.5f, x2 = b.x + b.w * 0.5f;
    float z1 = b.z - b.d * 0.5f, z2 = b.z + b.d * 0.5f;
    Vec3 b0 = { x1, 0, z1 }, b1 = { x2, 0, z1 }, b2 = { x2, 0, z2 }, b3 = { x1, 0, z2 };
    Vec3 t0 = { x1, b.h, z1 }, t1 = { x2, b.h, z1 }, t2 = { x2, b.h, z2 }, t3 = { x1, b.h, z2 };

    auto tryQuad = [&](Vec3 p0, Vec3 p1, Vec3 p2, Vec3 p3, COLORREF fill) {
        POINT s0, s1, s2, s3;
        float d0, d1, d2, d3;
if (Project3D(cam, p0, s0, d0) && Project3D(cam, p1, s1, d1) &&
Project3D(cam, p2, s2, d2) && Project3D(cam, p3, s3, d3)) {
DrawPoly4(hdc, s0, s1, s2, s3, fill, b.neonColor, 2);
}
};
tryQuad(b0, b1, t1, t0, b.wallColor);
tryQuad(b1, b2, t2, t1, b.wallColor);
tryQuad(b2, b3, t3, t2, b.wallColor);
tryQuad(b3, b0, t0, t3, b.wallColor);
Draw3DLine(hdc, cam, b0, t0, 2, b.neonColor);
Draw3DLine(hdc, cam, b1, t1, 2, b.neonColor);
Draw3DLine(hdc, cam, b2, t2, 2, b.neonColor);
Draw3DLine(hdc, cam, b3, t3, 2, b.neonColor);
Draw3DLine(hdc, cam, t0, t1, 3, b.neonColor);
Draw3DLine(hdc, cam, t1, t2, 3, b.neonColor);
Draw3DLine(hdc, cam, t2, t3, 3, b.neonColor);
Draw3DLine(hdc, cam, t3, t0, 3, b.neonColor);
}
void Draw3DOpponentCar(HDC hdc, const Camera3D& cam, const Car3D& car) {
POINT centerScr;
float depth;
if (!Project3D(cam, { car.x, 7.0f, car.z }, centerScr, depth)) return;
float scale = 460.0f / depth;
int halfW = std::max(8, (int)(13.0f * scale));
int halfH = std::max(6, (int)(8.5f * scale));
int cx = centerScr.x;
int cy = centerScr.y;
COLORREF bodyCol = car.isPolice ? RGB(235, 242, 255) : RGB(0, 245, 212);
COLORREF trimCol = car.isPolice ? RGB(30, 120, 255) : RGB(255, 65, 95);
DrawOutlinedRect(hdc, cx - halfW - 3, cy + 2, cx - halfW + 3, cy + halfH + 4, RGB(12, 14, 18), RGB(50, 60, 75), 1);
DrawOutlinedRect(hdc, cx + halfW - 3, cy + 2, cx + halfW + 3, cy + halfH + 4, RGB(12, 14, 18), RGB(50, 60, 75), 1);
DrawOutlinedRect(hdc, cx - halfW, cy - halfH / 2, cx + halfW, cy + halfH, bodyCol, trimCol, 2);
DrawOutlinedRect(hdc, cx - (int)(halfW * 0.72f), cy - halfH - (int)(halfH * 0.45f),
cx + (int)(halfW * 0.72f), cy - halfH / 2, RGB(20, 28, 44), trimCol, 2);
int lightR = std::max(2, (int)(2.8f * scale));
DrawCircle(hdc, cx - halfW + lightR + 2, cy + 2, lightR, RGB(255, 240, 150), RGB(255, 255, 255), 1);
DrawCircle(hdc, cx + halfW - lightR - 2, cy + 2, lightR, RGB(255, 240, 150), RGB(255, 255, 255), 1);
if (car.isPolice) {
bool flash = ((animFrame / 5) % 2 == 0);
int sirenR = std::max(3, (int)(3.8f * scale));
int roofY = cy - halfH - (int)(halfH * 0.55f);
DrawCircle(hdc, cx - halfW / 2, roofY, flash ? sirenR + 3 : sirenR, RGB(255, 45, 75), RGB(255, 255, 255), 1);
DrawCircle(hdc, cx + halfW / 2, roofY, !flash ? sirenR + 3 : sirenR, RGB(45, 160, 255), RGB(255, 255, 255), 1);
}
}
// --- LIVE RADAR MINIMAP (Shows You, Police Car, Cash Drop, & Arena Border!) ---
void DrawRadarMinimap(HDC hdc, int mx, int my, int size) {
DrawOutlinedRect(hdc, mx, my, mx + size, my + size, RGB(10, 15, 26), RGB(0, 245, 212), 2);
int cx = mx + size / 2;
int cy = my + size / 2;
// Crosshair grid inside radar
DrawLine(hdc, cx, my + 4, cx, my + size - 4, 1, RGB(26, 36, 56));
DrawLine(hdc, mx + 4, cy, mx + size - 4, cy, 1, RGB(26, 36, 56));
auto toMapX = [&](float wx) -> int {
float norm = std::max(-1.0f, std::min(1.0f, wx / MAP_HALF));
return cx + (int)(norm * (size * 0.44f));
};
auto toMapY = [&](float wz) -> int {
float norm = std::max(-1.0f, std::min(1.0f, wz / MAP_HALF));
return cy - (int)(norm * (size * 0.44f));
};
// 1. Cash Drop ($)
int cashMX = toMapX(cashX);
int cashMY = toMapY(cashZ);
DrawCircle(hdc, cashMX, cashMY, 5, RGB(60, 245, 130), RGB(255, 255, 255), 1);
// 2. Police Car (Flashing Red/Blue Siren Dot!)
int copMX = toMapX(copCar.x);
int copMY = toMapY(copCar.z);
bool flash = ((animFrame / 5) % 2 == 0);
DrawCircle(hdc, copMX, copMY, 5, flash ? RGB(255, 55, 85) : RGB(45, 155, 255), RGB(255, 255, 255), 1);
// 3. Player Getaway Car (Cyan Dot + Heading Line)
int pMX = toMapX(playerCar.x);
int pMY = toMapY(playerCar.z);
int noseX = pMX + (int)(sin(playerCar.yaw) * 10.0f);
int noseY = pMY - (int)(cos(playerCar.yaw) * 10.0f);
DrawLine(hdc, pMX, pMY, noseX, noseY, 2, RGB(255, 255, 255));
DrawCircle(hdc, pMX, pMY, 5, RGB(0, 245, 212), RGB(255, 255, 255), 1);
}
void DrawFirstPersonCockpit(HDC hdc, const Car3D& car, int ox, int oy) {
// Rear Windshield View when holding TAB!
if (fabs(car.lookYaw) > 2.1f) {
DrawLine(hdc, 0, 0, WIDTH, 0, 22, RGB(14, 18, 28));
DrawLine(hdc, 0, 0, 110, HEIGHT - 85, 24, RGB(16, 21, 34));
DrawLine(hdc, WIDTH, 0, WIDTH - 110, HEIGHT - 85, 24, RGB(16, 21, 34));
DrawLine(hdc, 115, 25, 85, 165, 2, RGB(45, 65, 95));
DrawPoly4(hdc, { 0, HEIGHT - 75 }, { WIDTH, HEIGHT - 75 }, { WIDTH, HEIGHT }, { 0, HEIGHT }, RGB(16, 21, 34), RGB(255, 65, 95), 3);
SetTextColor(hdc, RGB(255, 90, 110));
TextOutA(hdc, WIDTH / 2 - 115, HEIGHT - 52, "REAR WINDSHIELD [HOLD TAB]", 26);
DrawRadarMinimap(hdc, 24, HEIGHT - 112, 98);
return;
}
int headShiftX = (int)(sin(car.lookYaw) * 90.0f);
DrawLine(hdc, 0, 0, WIDTH, 0, 24, RGB(14, 18, 28));
DrawLine(hdc, 0, 0, 95 + headShiftX, HEIGHT - 125, 26, RGB(16, 21, 34));
DrawLine(hdc, WIDTH, 0, WIDTH - 95 + headShiftX, HEIGHT - 125, 26, RGB(16, 21, 34));
DrawLine(hdc, 150 + headShiftX, 35, 115 + headShiftX, 175, 2, RGB(45, 65, 95));
DrawLine(hdc, 170 + headShiftX, 45, 140 + headShiftX, 155, 1, RGB(35, 50, 75));
// Rear-View Mirror at Top of Windshield
int mirX1 = WIDTH / 2 - 115 + headShiftX;
int mirX2 = WIDTH / 2 + 115 + headShiftX;
DrawOutlinedRect(hdc, mirX1, 14, mirX2, 56, RGB(18, 24, 38), RGB(0, 245, 212), 2);
float dx = copCar.x - car.x, dz = copCar.z - car.z;
float distToCop = sqrt(dx * dx + dz * dz);
if (distToCop < 320.0f) {
bool flash = ((animFrame / 5) % 2 == 0);
int dotX = (mirX1 + mirX2) / 2 + (int)(std::max(-80.0f, std::min(80.0f, dx * 0.4f)));
DrawCircle(hdc, dotX - 8, 35, flash ? 6 : 3, RGB(255, 50, 80), RGB(255, 255, 255), 1);
DrawCircle(hdc, dotX + 8, 35, !flash ? 6 : 3, RGB(50, 160, 255), RGB(255, 255, 255), 1);
} else {
SetTextColor(hdc, RGB(120, 150, 180));
TextOutA(hdc, mirX1 + 65, 27, "REAR CLEAR", 10);
}
// Dashboard Hood
DrawPoly4(hdc,
{ 0, HEIGHT - 115 },
{ WIDTH, HEIGHT - 115 },
{ WIDTH, HEIGHT },
{ 0, HEIGHT },
RGB(16, 21, 34), RGB(0, 245, 212), 3);
// Live Radar Minimap on Left Side of Dashboard!
DrawRadarMinimap(hdc, 24, HEIGHT - 108, 98);
SetTextColor(hdc, RGB(175, 215, 245));
TextOutA(hdc, 134, HEIGHT - 102, "RADAR MAP:", 10);
SetTextColor(hdc, RGB(0, 245, 212));
TextOutA(hdc, 134, HEIGHT - 82, "CYAN = YOU", 10);
SetTextColor(hdc, RGB(255, 80, 100));
TextOutA(hdc, 134, HEIGHT - 64, "RED/BLUE = COP", 14);
SetTextColor(hdc, RGB(80, 245, 140));
TextOutA(hdc, 134, HEIGHT - 46, "GREEN = $ CASH", 14);
SetTextColor(hdc, RGB(255, 220, 110));
TextOutA(hdc, 134, HEIGHT - 28, "[TAB] LOOK BACK", 15);
// Digital Speedometer & Nitro Gauge on Right Side of Dashboard
DrawOutlinedRect(hdc, WIDTH / 2 + 125, HEIGHT - 98, WIDTH - 24, HEIGHT - 16, RGB(10, 14, 24), RGB(0, 245, 212), 2);
float totalSpd = sqrt(car.vx * car.vx + car.vz * car.vz);
int mph = (int)(totalSpd * 18.0f);
SetTextColor(hdc, RGB(0, 245, 212));
std::string spdTxt = std::to_string(mph) + " MPH" + (car.drifting ? " [DRIFT]" : "");
TextOutA(hdc, WIDTH / 2 + 145, HEIGHT - 84, spdTxt.c_str(), (int)spdTxt.size());
SetTextColor(hdc, RGB(255, 220, 80));
std::string ntrTxt = "NITRO: " + std::to_string((int)car.nitro) + "%  [SHIFT]";
TextOutA(hdc, WIDTH / 2 + 145, HEIGHT - 54, ntrTxt.c_str(), (int)ntrTxt.size());
// Steering Wheel & Animated Driver Hands
int wheelCX = WIDTH / 2 - 20 + ox;
int wheelCY = HEIGHT - 35 + oy;
int wheelR = 78;
float wheelAngle = car.steerVisual * 1.15f;
HPEN wPen = CreatePen(PS_SOLID, 12, RGB(32, 40, 58));
HGDIOBJ oldP = SelectObject(hdc, wPen);
HGDIOBJ oldB = SelectObject(hdc, GetStockObject(NULL_BRUSH));
Ellipse(hdc, wheelCX - wheelR, wheelCY - wheelR, wheelCX + wheelR, wheelCY + wheelR);
SelectObject(hdc, oldB);
SelectObject(hdc, oldP);
DeleteObject(wPen);
float lx = cos(wheelAngle + PI) * wheelR;
float ly = sin(wheelAngle + PI) * wheelR;
float rx = cos(wheelAngle) * wheelR;
float ry = sin(wheelAngle) * wheelR;
DrawLine(hdc, wheelCX, wheelCY, wheelCX + (int)lx, wheelCY + (int)ly, 8, RGB(45, 55, 78));
DrawLine(hdc, wheelCX, wheelCY, wheelCX + (int)rx, wheelCY + (int)ry, 8, RGB(45, 55, 78));
DrawCircle(hdc, wheelCX, wheelCY, 22, RGB(20, 26, 40), RGB(0, 245, 212), 3);
int leftHandX = wheelCX + (int)(cos(wheelAngle + PI * 0.88f) * wheelR);
int leftHandY = wheelCY + (int)(sin(wheelAngle + PI * 0.88f) * wheelR);
int rightHandX = wheelCX + (int)(cos(wheelAngle + PI * 0.12f) * wheelR);
int rightHandY = wheelCY + (int)(sin(wheelAngle + PI * 0.12f) * wheelR);
DrawLine(hdc, wheelCX - 140, HEIGHT + 10, leftHandX, leftHandY, 18, RGB(35, 48, 72));
DrawLine(hdc, wheelCX + 140, HEIGHT + 10, rightHandX, rightHandY, 18, RGB(35, 48, 72));
DrawCircle(hdc, leftHandX, leftHandY, 14, RGB(0, 245, 212), RGB(255, 255, 255), 2);
DrawCircle(hdc, rightHandX, rightHandY, 14, RGB(0, 245, 212), RGB(255, 255, 255), 2);
}
void UpdateCar3D(Car3D& c, bool gas, bool brake, bool left, bool right, bool drift, bool nitroBtn) {
float fwdX = sin(c.yaw);
float fwdZ = cos(c.yaw);
float rightX = cos(c.yaw);
float rightZ = -sin(c.yaw);
float forwardSpeed = c.vx * fwdX + c.vz * fwdZ;
float lateralSpeed = c.vx * rightX + c.vz * rightZ;
float accel = c.isPolice ? 0.24f : 0.27f;
float maxSpeed = c.isPolice ? 5.6f : 6.4f;
if (nitroBtn && c.nitro > 1.0f && gas) {
accel *= 1.65f;
maxSpeed *= 1.38f;
c.nitro = std::max(0.0f, c.nitro - 1.0f);
} else {
c.nitro = std::min(100.0f, c.nitro + 0.25f);
}
if (gas) forwardSpeed += accel;
if (brake) forwardSpeed -= accel * 0.8f;
float targetSteer = (right ? 1.0f : 0.0f) - (left ? 1.0f : 0.0f);
c.steerVisual += (targetSteer - c.steerVisual) * 0.25f;
float turnRate = drift ? 0.056f : 0.038f;
if (fabs(forwardSpeed) > 0.25f) {
float dir = (forwardSpeed >= 0) ? 1.0f : -1.0f;
c.yaw += c.steerVisual * turnRate * dir;
}
float lateralGrip = drift ? 0.92f : 0.76f;
lateralSpeed *= lateralGrip;
forwardSpeed *= 0.968f;
if (forwardSpeed > maxSpeed) forwardSpeed = maxSpeed;
if (forwardSpeed < -maxSpeed * 0.45f) forwardSpeed = -maxSpeed * 0.45f;
float newFwdX = sin(c.yaw), newFwdZ = cos(c.yaw);
float newRightX = cos(c.yaw), newRightZ = -sin(c.yaw);
c.vx = forwardSpeed * newFwdX + lateralSpeed * newRightX;
c.vz = forwardSpeed * newFwdZ + lateralSpeed * newRightZ;
c.x += c.vx;
c.z += c.vz;
c.drifting = (drift && fabs(forwardSpeed) > 2.2f) || (fabs(lateralSpeed) > 1.4f);
// Wide Open Arena Perimeter (Glowing Neon Barrier at +/- 450)
if (c.x < -MAP_HALF) { c.x = -MAP_HALF; c.vx *= -0.35f; }
if (c.x >  MAP_HALF) { c.x =  MAP_HALF; c.vx *= -0.35f; }
if (c.z < -MAP_HALF) { c.z = -MAP_HALF; c.vz *= -0.35f; }
if (c.z >  MAP_HALF) { c.z =  MAP_HALF; c.vz *= -0.35f; }
}
void ProcessNetwork() {
if (udpSock == INVALID_SOCKET) return;
DWORD now = GetTickCount();
if (netRole == 1 && !peerConnected && (now - lastDiscoveryTime > 500)) {
lastDiscoveryTime = now;
NetPacket b = {};
b.type = 1;
b.hostId = GetTickCount();
sockaddr_in bc = {};
bc.sin_family = AF_INET;
bc.sin_addr.s_addr = INADDR_BROADCAST;
bc.sin_port = htons(GAME_PORT);
SendNetPacket(b, bc);
}
if (peerConnected && (now - lastPingSent > 400)) {
lastPingSent = now;
NetPacket p = {};
p.type = 5;
p.timestamp = now;
SendNetPacket(p, peerAddr);
}
NetPacket pkt;
sockaddr_in sender;
int slen = sizeof(sender);
while (recvfrom(udpSock, (char*)&pkt, sizeof(pkt), 0, (sockaddr*)&sender, &slen) == sizeof(NetPacket)) {
if (pkt.magic != 0x4E443344) continue;
if (pkt.type == 1 && netRole == 2 && !peerConnected) {
discoveredHostIP = inet_ntoa(sender.sin_addr);
discoveredHostName = "DRIVER-" + std::to_string(pkt.hostId % 1000);
peerAddr = sender;
} else if (pkt.type == 2 && netRole == 1) {
peerAddr = sender;
peerConnected = true;
NetPacket ack = {};
ack.type = 3;
SendNetPacket(ack, peerAddr);
vsAI = false;
StartChase3D();
} else if (pkt.type == 3 && netRole == 2) {
peerConnected = true;
vsAI = false;
StartChase3D();
} else if (pkt.type == 5 && peerConnected) {
NetPacket pong = {};
pong.type = 6;
pong.timestamp = pkt.timestamp;
SendNetPacket(pong, peerAddr);
} else if (pkt.type == 6 && peerConnected) {
myPingMs = std::max(1, (int)(now - pkt.timestamp));
} else if (pkt.type == 4 && peerConnected && gameState == 1) {
peerPingMs = pkt.pingMs;
if (netRole == 1) {
copCar.x = pkt.x; copCar.z = pkt.z;
copCar.vx = pkt.vx; copCar.vz = pkt.vz;
copCar.yaw = pkt.yaw;
} else {
playerCar.x = pkt.x; playerCar.z = pkt.z;
playerCar.vx = pkt.vx; playerCar.vz = pkt.vz;
playerCar.yaw = pkt.yaw;
playerCar.hp = pkt.hp;
cashCollected = pkt.cash;
cashX = pkt.cashX; cashZ = pkt.cashZ;
}
}
}
}
void UpdateGame() {
animFrame++;
if (shakeTimer > 0) shakeTimer--;
ProcessNetwork();
if (gameState == 0) {
if (outerLandmarks.empty()) BuildOpenArena();
playerCar.steerVisual = sin(animFrame * 0.03f) * 0.45f;
static bool uL = false, dL = false, lL = false, rL = false, eL = false;
bool u = IsKeyDown(VK_UP) || IsKeyDown('W');
bool d = IsKeyDown(VK_DOWN) || IsKeyDown('S');
bool l = IsKeyDown(VK_LEFT) || IsKeyDown('A');
bool r = IsKeyDown(VK_RIGHT) || IsKeyDown('D');
bool e = IsKeyDown(VK_RETURN) || IsKeyDown(VK_SPACE);
if (u && !uL) menuCursor = (menuCursor + 2) % 3;
if (d && !dL) menuCursor = (menuCursor + 1) % 3;
if (menuCursor == 0) {
if (l && !lL) copDifficulty = (copDifficulty + 3) % 4;
if (r && !rL) copDifficulty = (copDifficulty + 1) % 4;
}
if (e && !eL) {
CloseNetwork();
if (menuCursor == 0) { vsAI = true; StartChase3D(); }
else if (menuCursor == 1) { typedIP = ""; InitNetwork(true); gameState = 3; }
else PostQuitMessage(0);
}
uL = u; dL = d; lL = l; rL = r; eL = e;
return;
}
if (gameState == 3) {
if (IsKeyDown(VK_ESCAPE)) { CloseNetwork(); gameState = 0; return; }
static bool tabL = false, jL = false, entL = false;
bool tab = IsKeyDown(VK_TAB);
if (tab && !tabL) InitNetwork(netRole != 1);
tabL = tab;
if (netRole == 2) {
bool j = IsKeyDown('J');
if (j && !jL && !discoveredHostIP.empty()) {
NetPacket req = {}; req.type = 2;
SendNetPacket(req, peerAddr);
}
jL = j;
bool ent = IsKeyDown(VK_RETURN);
if (ent && !entL && !typedIP.empty()) {
sockaddr_in t = {};
t.sin_family = AF_INET;
t.sin_addr.s_addr = inet_addr(typedIP.c_str());
t.sin_port = htons(GAME_PORT);
if (t.sin_addr.s_addr != INADDR_NONE) {
peerAddr = t;
NetPacket req = {}; req.type = 2;
SendNetPacket(req, peerAddr);
}
}
entL = ent;
}
return;
}
if (gameState == 2) {
if (IsKeyDown(VK_RETURN) || IsKeyDown(VK_SPACE)) { CloseNetwork(); gameState = 0; }
return;
}
if (IsKeyDown(VK_ESCAPE)) { CloseNetwork(); gameState = 0; return; }
Car3D& activeDriveCar = (netRole == 2) ? copCar : playerCar;
float targetLook = 0.0f;
if (IsKeyDown(VK_TAB) || IsKeyDown('C') || IsKeyDown('V')) targetLook = PI;
else if (IsKeyDown('Q')) targetLook = -1.25f;
else if (IsKeyDown('E')) targetLook = 1.25f;
activeDriveCar.lookYaw += (targetLook - activeDriveCar.lookYaw) * 0.25f;
bool gas = IsKeyDown(VK_UP) || IsKeyDown('W');
bool brk = IsKeyDown(VK_DOWN) || IsKeyDown('S');
bool trnL = IsKeyDown(VK_LEFT) || IsKeyDown('A');
bool trnR = IsKeyDown(VK_RIGHT) || IsKeyDown('D');
bool drf = IsKeyDown(VK_SPACE);
bool ntr = IsKeyDown(VK_SHIFT);
if (netRole == 0) {
UpdateCar3D(playerCar, gas, brk, trnL, trnR, drf, ntr);
float dx = playerCar.x - copCar.x;
float dz = playerCar.z - copCar.z;
float targetYaw = atan2(dx, dz);
float diff = targetYaw - copCar.yaw;
while (diff > PI) diff -= 2 * PI;
while (diff < -PI) diff += 2 * PI;
bool aiL = (diff < -0.10f);
bool aiR = (diff > 0.10f);
bool aiDrift = (fabs(diff) > 0.75f && copDifficulty >= 1);
bool aiNitro = (copDifficulty >= 2 && fabs(diff) < 0.25f && copCar.nitro > 40.0f);
UpdateCar3D(copCar, true, false, aiL, aiR, aiDrift, aiNitro);
} else if (netRole == 1) {
UpdateCar3D(playerCar, gas, brk, trnL, trnR, drf, ntr);
NetPacket pkt = {};
pkt.type = 4;
pkt.x = playerCar.x; pkt.z = playerCar.z;
pkt.vx = playerCar.vx; pkt.vz = playerCar.vz;
pkt.yaw = playerCar.yaw;
pkt.hp = playerCar.hp; pkt.cash = cashCollected;
pkt.cashX = cashX; pkt.cashZ = cashZ;
pkt.pingMs = myPingMs;
SendNetPacket(pkt, peerAddr);
} else if (netRole == 2) {
UpdateCar3D(copCar, gas, brk, trnL, trnR, drf, ntr);
NetPacket pkt = {};
pkt.type = 4;
pkt.x = copCar.x; pkt.z = copCar.z;
pkt.vx = copCar.vx; pkt.vz = copCar.vz;
pkt.yaw = copCar.yaw;
pkt.pingMs = myPingMs;
SendNetPacket(pkt, peerAddr);
}
float cdx = playerCar.x - cashX;
float cdz = playerCar.z - cashZ;
if ((cdx * cdx + cdz * cdz) < 34.0f * 34.0f) {
cashCollected += 100;
playerCar.nitro = std::min(100.0f, playerCar.nitro + 35.0f);
SpawnNextCash3D();
if (cashCollected >= TARGET_CASH) {
winnerText = "GETAWAY ESCAPED WITH $1,000!";
gameState = 2;
}
}
float rdx = playerCar.x - copCar.x;
float rdz = playerCar.z - copCar.z;
float rdist = sqrt(rdx * rdx + rdz * rdz);
if (rdist < 26.0f && rdist > 0.01f) {
float nx = rdx / rdist, nz = rdz / rdist;
playerCar.x += nx * 18.0f;
playerCar.z += nz * 18.0f;
copCar.x -= nx * 12.0f;
copCar.z -= nz * 12.0f;
playerCar.vx += nx * 3.5f;
playerCar.vz += nz * 3.5f;
playerCar.hp = std::max(0, playerCar.hp - 12);
shakeTimer = 12;
if (playerCar.hp <= 0) {
winnerText = "BUSTED! THE POLICE WRECKED YOUR CAR!";
gameState = 2;
}
}
}
void Render3DWorld(HDC hdc, const Camera3D& cam) {
int horizonY = (int)(HEIGHT * 0.44f);
DrawBox(hdc, { 0, 0, WIDTH, horizonY }, RGB(10, 14, 26));
DrawBox(hdc, { 0, horizonY, WIDTH, HEIGHT }, RGB(24, 28, 38));
DrawLine(hdc, 0, horizonY, WIDTH, horizonY, 2, RGB(0, 180, 210));
// Wide Open 3D Neon Drift Plaza Grid
for (float gx = -MAP_HALF; gx <= MAP_HALF; gx += 90.0f) {
Draw3DLine(hdc, cam, { gx, 0.0f, -MAP_HALF }, { gx, 0.0f, MAP_HALF }, 1, RGB(42, 50, 68));
}
for (float gz = -MAP_HALF; gz <= MAP_HALF; gz += 90.0f) {
Draw3DLine(hdc, cam, { -MAP_HALF, 0.0f, gz }, { MAP_HALF, 0.0f, gz }, 1, RGB(42, 50, 68));
}
// Glowing Outer Arena Perimeter Rails
Draw3DLine(hdc, cam, { -MAP_HALF, 4.0f, -MAP_HALF }, {  MAP_HALF, 4.0f, -MAP_HALF }, 3, RGB(255, 65, 95));
Draw3DLine(hdc, cam, {  MAP_HALF, 4.0f, -MAP_HALF }, {  MAP_HALF, 4.0f,  MAP_HALF }, 3, RGB(255, 65, 95));
Draw3DLine(hdc, cam, {  MAP_HALF, 4.0f,  MAP_HALF }, { -MAP_HALF, 4.0f,  MAP_HALF }, 3, RGB(255, 65, 95));
Draw3DLine(hdc, cam, { -MAP_HALF, 4.0f,  MAP_HALF }, { -MAP_HALF, 4.0f, -MAP_HALF }, 3, RGB(255, 65, 95));
// Skyline Towers outside the perimeter
for (const auto& b : outerLandmarks) {
Draw3DLandmark(hdc, cam, b);
}
// 3D Glowing Green Cash Beacon Pillar
POINT cashScr;
float cashDepth;
if (Project3D(cam, { cashX, 10.0f, cashZ }, cashScr, cashDepth)) {
int r = std::max(6, (int)(340.0f / cashDepth));
Draw3DLine(hdc, cam, { cashX, 0.0f, cashZ }, { cashX, 120.0f, cashZ }, 3, RGB(60, 245, 130));
DrawCircle(hdc, cashScr.x, cashScr.y, r, RGB(60, 245, 130), RGB(255, 255, 255), 2);
}
const Car3D& otherCar = (netRole == 2) ? playerCar : copCar;
Draw3DOpponentCar(hdc, cam, otherCar);
}
void RenderGame(HDC hdc) {
SetBkMode(hdc, TRANSPARENT);
int ox = (shakeTimer > 0) ? ((rand() % 9) - 4) : 0;
int oy = (shakeTimer > 0) ? ((rand() % 9) - 4) : 0;
if (gameState == 0) {
Camera3D menuCam = { 0.0f, 16.0f, -15.0f, sin(animFrame * 0.012f) * 0.22f };
Render3DWorld(hdc, menuCam);
DrawFirstPersonCockpit(hdc, playerCar, 0, 0);
DrawOutlinedRect(hdc, 210, 72, 750, 395, RGB(12, 18, 32), RGB(0, 245, 212), 2);
HFONT tf = CreateFontA(42, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
HGDIOBJ oldF = SelectObject(hdc, tf);
SetTextColor(hdc, RGB(0, 245, 212));
TextOutA(hdc, 275, 88, "NEON DRIFT 3D: OPEN CITY", 24);
SelectObject(hdc, oldF);
DeleteObject(tf);
SetTextColor(hdc, RGB(195, 220, 245));
TextOutA(hdc, 345, 135, "FIRST-PERSON CHASE  |  BY MUHAMMAD ALI", 38);
for (int i = 0; i < 3; i++) {
int y = 175 + i * 50;
bool sel = (i == menuCursor);
std::string txt;
if (i == 0) txt = "PLAY 3D CHASE  (COP AI: < " + GetDiffName(copDifficulty) + " >)";
else if (i == 1) txt = "LAN MULTIPLAYER (COPS VS GETAWAY 3D)";
else txt = "QUIT GAME";
DrawOutlinedRect(hdc, 250, y, 710, y + 38, sel ? RGB(34, 62, 94) : RGB(18, 25, 42), sel ? RGB(255, 235, 150) : RGB(70, 95, 130), 2);
SetTextColor(hdc, sel ? RGB(255, 235, 150) : RGB(230, 244, 255));
TextOutA(hdc, 315, y + 11, txt.c_str(), (int)txt.size());
}
SetTextColor(hdc, RGB(150, 235, 190));
TextOutA(hdc, 245, 340, "ARROWS: Drive  |  SPACE: Drift  |  SHIFT: Nitro  |  TAB: Look Behind!", 68);
TextOutA(hdc, 310, 365, "Q / E: Look Left & Right  |  F11: Fullscreen", 44);
return;
}
if (gameState == 3) {
DrawBox(hdc, { 0, 0, WIDTH, HEIGHT }, RGB(12, 17, 28));
DrawOutlinedRect(hdc, 150, 70, 810, 460, RGB(18, 25, 42), RGB(0, 245, 212), 3);
SetTextColor(hdc, RGB(0, 245, 212));
TextOutA(hdc, 345, 95, "3D LAN & DIRECT-IP CHASE LOBBY", 30);
std::string ipStr = "YOUR PC IP:  " + GetLocalIPString() + "  (Port 54322)";
SetTextColor(hdc, RGB(255, 235, 150));
TextOutA(hdc, 330, 132, ipStr.c_str(), (int)ipStr.size());
DrawOutlinedRect(hdc, 220, 170, 740, 215, RGB(30, 44, 70), RGB(255, 185, 30), 2);
std::string rStr = (netRole == 1)
? "ROLE: [ HOSTING GETAWAY P1 ]  (Press TAB to switch to POLICE P2)"
: "ROLE: [ JOINING AS POLICE P2 ]  (Press TAB to switch to HOST)";
TextOutA(hdc, 255, 185, rStr.c_str(), (int)rStr.size());
if (netRole == 1) {
SetTextColor(hdc, RGB(120, 245, 160));
TextOutA(hdc, 270, 255, "Broadcasting LAN signal... Waiting for Police P2 to join!", 57);
} else {
DrawOutlinedRect(hdc, 210, 240, 750, 305, RGB(14, 19, 32), RGB(120, 235, 160), 2);
if (!discoveredHostIP.empty()) {
std::string fStr = "FOUND HOST: " + discoveredHostName + " (" + discoveredHostIP + ") -> Press [J] to Join!";
SetTextColor(hdc, RGB(120, 245, 160));
TextOutA(hdc, 235, 265, fStr.c_str(), (int)fStr.size());
} else {
SetTextColor(hdc, RGB(170, 195, 220));
TextOutA(hdc, 315, 265, "Scanning Wi-Fi / LAN for Getaway hosts...", 41);
}
DrawOutlinedRect(hdc, 210, 325, 750, 385, RGB(14, 19, 32), RGB(0, 245, 212), 2);
std::string pStr = "OR TYPE HOST IP & PRESS [ENTER]:  " + typedIP + ((animFrame / 15 % 2 == 0) ? "_" : "");
SetTextColor(hdc, RGB(255, 255, 255));
TextOutA(hdc, 235, 348, pStr.c_str(), (int)pStr.size());
}
SetTextColor(hdc, RGB(180, 205, 230));
TextOutA(hdc, 355, 420, "Press [ESC] for Main Menu", 25);
return;
}
if (gameState == 2) {
DrawBox(hdc, { 0, 0, WIDTH, HEIGHT }, RGB(12, 17, 28));
DrawOutlinedRect(hdc, 200, 160, 760, 370, RGB(18, 24, 40), RGB(255, 235, 150), 3);
SetTextColor(hdc, RGB(255, 235, 150));
TextOutA(hdc, 345, 220, winnerText.c_str(), (int)winnerText.size());
SetTextColor(hdc, RGB(0, 245, 212));
TextOutA(hdc, 365, 290, "Press [ENTER] for Main Menu", 27);
return;
}
const Car3D& myCar = (netRole == 2) ? copCar : playerCar;
Camera3D eyeCam = { myCar.x, 15.0f, myCar.z, myCar.yaw + myCar.lookYaw };
Render3DWorld(hdc, eyeCam);
DrawFirstPersonCockpit(hdc, myCar, ox, oy);
DrawOutlinedRect(hdc, 20, 14, 260, 48, RGB(14, 19, 32), RGB(0, 245, 212), 2);
SetTextColor(hdc, RGB(0, 245, 212));
std::string hpTxt = "ARMOR: " + std::to_string(playerCar.hp) + "%";
TextOutA(hdc, 35, 23, hpTxt.c_str(), (int)hpTxt.size());
DrawOutlinedRect(hdc, WIDTH - 260, 14, WIDTH - 20, 48, RGB(14, 19, 32), RGB(80, 245, 140), 2);
SetTextColor(hdc, RGB(80, 245, 140));
std::string cashTxt = "CASH: $" + std::to_string(cashCollected) + " / $1000";
TextOutA(hdc, WIDTH - 242, 23, cashTxt.c_str(), (int)cashTxt.size());
}
LRESULT CALLBACK WindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
if (uMsg == WM_DESTROY) { PostQuitMessage(0); return 0; }
if (uMsg == WM_ERASEBKGND) { return 1; }
if (uMsg == WM_PAINT) { PAINTSTRUCT ps; BeginPaint(hwnd, &ps); EndPaint(hwnd, &ps); return 0; }
if (uMsg == WM_KEYDOWN && wParam == VK_F11) { ToggleFullscreen(hwnd); return 0; }
if (uMsg == WM_CHAR && gameState == 3 && netRole == 2) {
char ch = (char)wParam;
if ((ch >= '0' && ch <= '9') || ch == '.') {
if (typedIP.size() < 15) typedIP += ch;
} else if (ch == 8 && !typedIP.empty()) {
typedIP.pop_back();
}
return 0;
}
return DefWindowProc(hwnd, uMsg, wParam, lParam);
}
int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int nCmdShow) {
WSADATA wsaData;
WSAStartup(MAKEWORD(2, 2), &wsaData);
WNDCLASSEXA wc = { sizeof(WNDCLASSEXA) };
wc.lpfnWndProc = WindowProc;
wc.hInstance = hInstance;
wc.lpszClassName = "NeonDrift3DClass";
wc.hCursor = LoadCursor(NULL, IDC_ARROW);
RegisterClassExA(&wc);
HWND hwnd = CreateWindowExA(0, "NeonDrift3DClass", "Neon Drift 3D: Open City Chase - By Muhammad Ali",
WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, WIDTH + 16, HEIGHT + 39, NULL, NULL, hInstance, NULL);
g_hwnd = hwnd;
ShowWindow(hwnd, nCmdShow);
MSG msg = {};
while (msg.message != WM_QUIT) {
if (PeekMessage(&msg, NULL, 0, 0, PM_REMOVE)) {
TranslateMessage(&msg);
DispatchMessage(&msg);
} else {
UpdateGame();
RECT cr;
GetClientRect(hwnd, &cr);
int winW = cr.right - cr.left, winH = cr.bottom - cr.top;
if (winW > 0 && winH > 0) {
HDC hdc = GetDC(hwnd);
HDC memDC = CreateCompatibleDC(hdc);
HBITMAP memBM = CreateCompatibleBitmap(hdc, WIDTH, HEIGHT);
SelectObject(memDC, memBM);
RenderGame(memDC);
HDC finalDC = CreateCompatibleDC(hdc);
HBITMAP finalBM = CreateCompatibleBitmap(hdc, winW, winH);
SelectObject(finalDC, finalBM);
RECT full = { 0, 0, winW, winH };
DrawBox(finalDC, full, RGB(5, 7, 12));
float scale = std::min((float)winW / WIDTH, (float)winH / HEIGHT);
int dw = (int)(WIDTH * scale), dh = (int)(HEIGHT * scale);
SetStretchBltMode(finalDC, HALFTONE);
StretchBlt(finalDC, (winW - dw) / 2, (winH - dh) / 2, dw, dh, memDC, 0, 0, WIDTH, HEIGHT, SRCCOPY);
BitBlt(hdc, 0, 0, winW, winH, finalDC, 0, 0, SRCCOPY);
DeleteObject(finalBM); DeleteDC(finalDC);
DeleteObject(memBM); DeleteDC(memDC);
ReleaseDC(hwnd, hdc);
}
Sleep(16);
}
}
CloseNetwork();
WSACleanup();
return 0;
}
