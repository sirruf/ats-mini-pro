#include "Common.h"
#include "Storage.h"
#include "Themes.h"
#include "Utils.h"
#include "Menu.h"
#include "Draw.h"
#include "Ui.h"

#include <WiFi.h>
#include <WiFiMulti.h>
#include <WiFiUdp.h>
#include <AsyncTCP.h>
#include <ESPAsyncWebServer.h>
#include <LittleFS.h>
#include <NTPClient.h>
#include <ESPmDNS.h>
#include <memory>

#define CONNECT_TIME  3000  // Time of inactivity to start connecting WiFi

WiFiMulti wifiMulti;

//
// Access Point (AP) mode settings
//
static const char *apSSID    = RECEIVER_NAME;
static const char *apPWD     = 0;       // No password
static const int   apChannel = 10;      // WiFi channel number (1..13)
static const bool  apHideMe  = false;   // TRUE: disable SSID broadcast
static const int   apClients = 3;       // Maximum simultaneous connected clients

static uint16_t ajaxInterval = 2500;

static bool itIsTimeToWiFi = false; // TRUE: Need to connect to WiFi
static uint32_t connectTime = millis();

// Settings
String loginUsername = "";
String loginPassword = "";

// AsyncWebServer object on port 80
AsyncWebServer server(80);

// NTP Client to get time
WiFiUDP ntpUDP;
NTPClient ntpClient(ntpUDP, "pool.ntp.org");

static bool wifiInitAP();
static bool wifiConnect();
static void webInit();

static void webSetConfig(AsyncWebServerRequest *request);

static const String webInputField(const String &name, const String &value, bool pass = false);
static const String webStyleSheet();
static const String webPage(const String &body);
static const String webUtcOffsetSelector();
static const String webThemeSelector();
static const String webRadioPage();
static const String webMemoryPage();
static const String webConfigPage();
static String webGetStatusJSON();
static void webApiStatus(AsyncWebServerRequest *request);
static void webApiSeek(AsyncWebServerRequest *request);
static void webApiScan(AsyncWebServerRequest *request);
static void webApiScreenshot(AsyncWebServerRequest *request);

// Controls are refused while a spectrum sweep owns the chip
template<void (*handler)(AsyncWebServerRequest *)>
static void webIdle(AsyncWebServerRequest *request)
{
  if(sweepBusy()) request->send(409, "application/json", "{\"error\":\"the radio is scanning\"}");
  else handler(request);
}
static void webApiTune(AsyncWebServerRequest *request);
static void webApiMode(AsyncWebServerRequest *request);
static void webApiBand(AsyncWebServerRequest *request);
static void webApiVolume(AsyncWebServerRequest *request);
static void webApiBandwidth(AsyncWebServerRequest *request);
static void webApiMemory(AsyncWebServerRequest *request);
static void webApiSet(AsyncWebServerRequest *request);
static void webApiAutoscan(AsyncWebServerRequest *request);

//
// Delayed WiFi connection
//
void netRequestConnect()
{
  connectTime = millis();
  itIsTimeToWiFi = true;
}

void netTickTime()
{
  // Connect to WiFi if requested
  if(itIsTimeToWiFi && ((millis() - connectTime) > CONNECT_TIME))
  {
    netInit(wifiModeIdx);
    connectTime = millis();
    itIsTimeToWiFi = false;
  }
}

// Reconnect WiFi in a one-shot background task so the blocking netInit() (which waits for the
// association) does NOT stall the main loop — used on wake from light-sleep, where a loop-side
// netInit made the encoder freeze for a couple of seconds while WiFi came up.
static void netReconnectTask(void *arg)
{
  netInit(wifiModeIdx, false);
  vTaskDelete(NULL);
}

void netReconnectAsync()
{
  itIsTimeToWiFi = false;   // don't also let netTickTime() fire a loop-side netInit
  xTaskCreatePinnedToCore(netReconnectTask, "netReconn", 8192, NULL, 1, NULL, 0);
}

// Periodic NTP sync, offloaded so the UDP round-trip doesn't briefly stall the loop.
static volatile bool s_ntpSyncing = false;
static void ntpSyncTask(void *arg)
{
  ntpSyncTime();
  s_ntpSyncing = false;
  vTaskDelete(NULL);
}

void ntpSyncAsync()
{
  if(s_ntpSyncing) return;
  s_ntpSyncing = true;
  if(xTaskCreatePinnedToCore(ntpSyncTask, "ntpSync", 4096, NULL, 1, NULL, 0) != pdPASS)
    s_ntpSyncing = false;
}

//
// Get current connection status
// (-1 - not connected, 0 - disabled, 1 - connected, 2 - connected to network)
//
int8_t getWiFiStatus()
{
  wifi_mode_t mode = WiFi.getMode();

  switch(mode)
  {
    case WIFI_MODE_NULL:
      return(0);
    case WIFI_AP:
      return(WiFi.softAPgetStationNum()? 1 : -1);
    case WIFI_STA:
      return(WiFi.status()==WL_CONNECTED? 2 : -1);
    case WIFI_AP_STA:
      return((WiFi.status()==WL_CONNECTED)? 2 : WiFi.softAPgetStationNum()? 1 : -1);
    default:
      return(-1);
  }
}

char *getWiFiIPAddress()
{
  static char ip[16];
  return strcpy(ip, WiFi.status()==WL_CONNECTED ? WiFi.localIP().toString().c_str() : "");
}

//
// Stop WiFi hardware
//
void netStop()
{
  wifi_mode_t mode = WiFi.getMode();

  MDNS.end();

  // If network connection up, shut it down
  if((mode==WIFI_STA) || (mode==WIFI_AP_STA))
    WiFi.disconnect(true);

  // If access point up, shut it down
  if((mode==WIFI_AP) || (mode==WIFI_AP_STA))
    WiFi.softAPdisconnect(true);

  WiFi.mode(WIFI_MODE_NULL);
}

//
// Initialize WiFi network and services
//
void netInit(uint8_t netMode, bool showStatus)
{
  // Always disable WiFi first
  netStop();

  switch(netMode)
  {
    case NET_OFF:
      // Do not initialize WiFi if disabled
      return;
    case NET_AP_ONLY:
      // Start WiFi access point if requested
      WiFi.mode(WIFI_AP);
      // Let user see connection status if successful
      if(wifiInitAP() && showStatus) delay(2000);
      break;
    case NET_AP_CONNECT:
      // Start WiFi access point if requested
      WiFi.mode(WIFI_AP_STA);
      // Let user see connection status if successful
      if(wifiInitAP() && showStatus) delay(2000);
      break;
    default:
      // No access point
      WiFi.mode(WIFI_STA);
      break;
  }

  // Initialize WiFi and try connecting to a network
  if(netMode>NET_AP_ONLY && wifiConnect())
  {
    // Let user see connection status if successful
    if(netMode!=NET_SYNC && showStatus) delay(2000);

    // NTP time updates will happen every 5 minutes
    ntpClient.setUpdateInterval(5*60*1000);

    // Get NTP time from the network
    clockReset();
    for(int j=0 ; j<10 ; j++)
      if(ntpSyncTime()) break; else delay(500);
  }

  // If only connected to sync...
  if(netMode==NET_SYNC)
  {
    // Drop network connection
    WiFi.disconnect(true);
    WiFi.mode(WIFI_MODE_NULL);
  }
  else
  {
    // Initialize web server for remote configuration
    webInit();

    // Initialize mDNS
    MDNS.begin("atsmini"); // Set the hostname to "atsmini.local"
    MDNS.addService("http", "tcp", 80);
  }
}

//
// Returns TRUE if NTP time is available
//
bool ntpIsAvailable()
{
  return(ntpClient.isTimeSet());
}

//
// Update NTP time and synchronize clock with NTP time
//
bool ntpSyncTime()
{
  if(WiFi.status()==WL_CONNECTED)
  {
    ntpClient.update();

    if(ntpClient.isTimeSet())
      return(clockSet(
        ntpClient.getHours(),
        ntpClient.getMinutes(),
        ntpClient.getSeconds()
      ));
  }
  return(false);
}

//
// Initialize WiFi access point (AP)
//
static bool wifiInitAP()
{
  // These are our own access point (AP) addresses
  IPAddress ip(10, 1, 1, 1);
  IPAddress gateway(10, 1, 1, 1);
  IPAddress subnet(255, 255, 255, 0);

  // Start as access point (AP)
  WiFi.softAP(apSSID, apPWD, apChannel, apHideMe, apClients);
  WiFi.softAPConfig(ip, gateway, subnet);

  drawScreen(
    ("Use Access Point " + String(apSSID)).c_str(),
    ("IP : " + WiFi.softAPIP().toString() + " or atsmini.local").c_str()
  );

  ajaxInterval = 2500;
  return(true);
}

//
// Connect to a WiFi network
//
static bool wifiConnect()
{
  String status = "Connecting to WiFi network...";

  // Clean credentials
  wifiMulti.APlistClean();

  // Get the preferences
  prefs.begin("network", true, STORAGE_PARTITION);
  loginUsername = prefs.getString("loginusername", "");
  loginPassword = prefs.getString("loginpassword", "");

  // Try connecting to known WiFi networks
  for(int j=0 ; (j<3) ; j++)
  {
    char nameSSID[16], namePASS[16];
    sprintf(nameSSID, "wifissid%d", j+1);
    sprintf(namePASS, "wifipass%d", j+1);

    String ssid = prefs.getString(nameSSID, "");
    String password = prefs.getString(namePASS, "");

    if(ssid != "")
      wifiMulti.addAP(ssid.c_str(), password.c_str());
  }

  // Done with preferences
  prefs.end();

  drawScreen(status.c_str());

  // If failed connecting to WiFi network...
  if (wifiMulti.run() != WL_CONNECTED)
  {
    // WiFi connection failed
    drawScreen(status.c_str(), "No WiFi connection");
    // Done
    return(false);
  }
  else
  {
    // WiFi connection succeeded
    drawScreen(
      ("Connected to WiFi network (" + WiFi.SSID() + ")").c_str(),
      ("IP : " + WiFi.localIP().toString() + " or atsmini.local").c_str()
    );
    // Done
    ajaxInterval = 1000;
    return(true);
  }
}

//
// Initialize internal web server
//
static void webInit()
{
  server.on("/memory", HTTP_ANY, [] (AsyncWebServerRequest *request) {
    request->send(200, "text/html", webMemoryPage());
  });

  server.on("/config", HTTP_ANY, [] (AsyncWebServerRequest *request) {
    if(loginUsername != "" && loginPassword != "")
      if(!request->authenticate(loginUsername.c_str(), loginPassword.c_str()))
        return request->requestAuthentication();
    request->send(200, "text/html", webConfigPage());
  });

  // API endpoint: GET /api/status
  server.on("/api/status", HTTP_GET, webApiStatus);

  // API endpoint: GET/POST /api/seek
  server.on("/api/seek", HTTP_ANY, webIdle<webApiSeek>);
  server.on("/api/scan", HTTP_ANY, webApiScan);
  server.on("/api/screenshot", HTTP_GET, webApiScreenshot);

  // Control API (ats-mini-pro)
  server.on("/api/tune",      HTTP_ANY, webIdle<webApiTune>);
  server.on("/api/mode",      HTTP_ANY, webIdle<webApiMode>);
  server.on("/api/band",      HTTP_ANY, webIdle<webApiBand>);
  server.on("/api/volume",    HTTP_ANY, webIdle<webApiVolume>);
  server.on("/api/bandwidth", HTTP_ANY, webIdle<webApiBandwidth>);
  server.on("/api/memory",    HTTP_ANY, webApiMemory);
  server.on("/api/set",       HTTP_ANY, webIdle<webApiSet>);
  server.on("/api/autoscan",  HTTP_ANY, webIdle<webApiAutoscan>);

  // Agent / MCP helper page + the skill file (both live in LittleFS).
  server.on("/mcp", HTTP_ANY, [] (AsyncWebServerRequest *request) {
    request->send(LittleFS, "/mcp.html", "text/html");
  });
  server.on("/SKILL.md", HTTP_ANY, [] (AsyncWebServerRequest *request) {
    request->send(LittleFS, "/SKILL.md", "text/plain; charset=utf-8");
  });

  // Serve the LVGL-era web UI from LittleFS (index.html / style.css / app.js). Registered
  // after the /api and /config routes so those specific handlers win; this catches "/" and
  // the static assets. Replaces the old built-in webRadioPage().
  server.serveStatic("/", LittleFS, "/").setDefaultFile("index.html");

  server.onNotFound([] (AsyncWebServerRequest *request) {
    request->send(404, "text/plain", "Not found");
  });

  // This method saves configuration form contents
  server.on("/setconfig", HTTP_ANY, webSetConfig);

  // Start web server
  server.begin();
}

void webSetConfig(AsyncWebServerRequest *request)
{
  uint32_t prefsSave = 0;

  // Start modifying preferences
  prefs.begin("network", false, STORAGE_PARTITION);

  // Save user name and password
  if(request->hasParam("username", true) && request->hasParam("password", true))
  {
    loginUsername = request->getParam("username", true)->value();
    loginPassword = request->getParam("password", true)->value();

    prefs.putString("loginusername", loginUsername);
    prefs.putString("loginpassword", loginPassword);
  }

  // Save SSIDs and their passwords
  bool haveSSID = false;
  for(int j=0 ; j<3 ; j++)
  {
    char nameSSID[16], namePASS[16];

    sprintf(nameSSID, "wifissid%d", j+1);
    sprintf(namePASS, "wifipass%d", j+1);

    if(request->hasParam(nameSSID, true) && request->hasParam(namePASS, true))
    {
      String ssid = request->getParam(nameSSID, true)->value();
      String pass = request->getParam(namePASS, true)->value();
      prefs.putString(nameSSID, ssid);
      prefs.putString(namePASS, pass);
      haveSSID |= ssid != "" && pass != "";
    }
  }

  // Save time zone
  if(request->hasParam("utcoffset", true))
  {
    String utcOffset = request->getParam("utcoffset", true)->value();
    utcOffsetIdx = utcOffset.toInt();
    clockRefreshTime();
    prefsSave |= SAVE_SETTINGS;
  }

  // Save theme
  if(request->hasParam("theme", true))
  {
    String theme = request->getParam("theme", true)->value();
    themeIdx = theme.toInt();
    prefsSave |= SAVE_SETTINGS;
  }

  // Save scroll direction and menu zoom
  scrollDirection = request->hasParam("scroll", true)? -1 : 1;
  zoomMenu        = request->hasParam("zoom", true);
  prefsSave |= SAVE_SETTINGS;

  // Done with the preferences
  prefs.end();

  // Save preferences immediately
  prefsRequestSave(prefsSave, true);

  // Show config page again
  request->redirect("/config");

  // If we are currently in AP mode, and infrastructure mode requested,
  // and there is at least one SSID / PASS pair, request network connection
  if(haveSSID && (wifiModeIdx>NET_AP_ONLY) && (WiFi.status()!=WL_CONNECTED))
    netRequestConnect();
}

static const String webInputField(const String &name, const String &value, bool pass)
{
  String newValue(value);

  newValue.replace("\"", "&quot;");
  newValue.replace("'", "&apos;");

  return(
    "<INPUT TYPE='" + String(pass? "PASSWORD":"TEXT") + "' NAME='" +
    name + "' VALUE='" + newValue + "'>"
  );
}

static const String webStyleSheet()
{
  // Dark theme matching the LittleFS-served main UI (/style.css palette).
  return
"BODY{margin:0;padding:26px 12px;background:#070b12;color:#eaf2ff;"
  "font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,sans-serif;}"
"H1{text-align:center;color:#2fe0ff;font-weight:600;letter-spacing:1px;}"
"A{color:#2fe0ff;text-decoration:none;}"
"A:hover{text-decoration:underline;}"
"TABLE{width:100%;max-width:560px;border:0;margin:16px auto;"
  "border-collapse:separate;border-spacing:0 6px;}"
"TH,TD{padding:0.55em 0.7em;}"
"TH.HEADING{background:#1b2736;color:#2fe0ff;text-align:center;"
  "border-radius:8px;letter-spacing:1px;font-size:0.95em;}"
"TD.LABEL{text-align:right;color:#b8c8db;width:40%;}"
"INPUT[type=text],INPUT[type=password],SELECT{width:95%;padding:0.5em;"
  "background:#10202e;color:#eaf2ff;border:1px solid rgba(255,255,255,0.15);"
  "border-radius:6px;box-sizing:border-box;}"
"INPUT[type=submit]{width:60%;padding:0.6em 0;background:#2fe0ff;color:#061018;"
  "border:none;border-radius:8px;font-weight:600;letter-spacing:1px;cursor:pointer;}"
"INPUT[type=submit]:hover{background:#66ecff;}"
"INPUT[type=checkbox]{width:18px;height:18px;accent-color:#2fe0ff;}"
".CENTER{text-align:center;}"
;
}

static const String webPage(const String &body)
{
  return
"<!DOCTYPE HTML>"
"<HTML>"
"<HEAD>"
  "<META CHARSET='UTF-8'>"
  "<META NAME='viewport' CONTENT='width=device-width, initial-scale=1.0'>"
  "<TITLE>ATS-Mini Config</TITLE>"
  "<STYLE>" + webStyleSheet() + "</STYLE>"
"</HEAD>"
"<BODY STYLE='font-family: sans-serif;'>" + body + "</BODY>"
"</HTML>"
;
}

static const String webUtcOffsetSelector()
{
  String result = "";

  for(int i=0 ; i<getTotalUTCOffsets(); i++)
  {
    char text[64];

    sprintf(text,
      "<OPTION VALUE='%d'%s>%s</OPTION>",
      i, utcOffsetIdx==i? " SELECTED":"",
      utcOffsets[i].desc
    );

    result += text;
  }

  return(result);
}

static const String webThemeSelector()
{
  String result = "";

  for(int i=0 ; i<getTotalThemes(); i++)
  {
    char text[64];

    sprintf(text,
      "<OPTION VALUE='%d'%s>%s</OPTION>",
       i, themeIdx==i? " SELECTED":"", theme[i].name
    );

    result += text;
  }

  return(result);
}

static const String webRadioPage()
{
  String ip = "";
  String ssid = "";
  String freq = currentMode == FM?
    String(currentFrequency / 100.0) + "MHz "
  : String(currentFrequency + currentBFO / 1000.0) + "kHz ";

  if(WiFi.status()==WL_CONNECTED)
  {
    ip = WiFi.localIP().toString();
    ssid = WiFi.SSID();
  }
  else
  {
    ip = WiFi.softAPIP().toString();
    ssid = String(apSSID);
  }

  return webPage(
"<H1>ATS-Mini Pocket Receiver</H1>"
"<P ALIGN='CENTER'>"
  "<A HREF='/memory'>Memory</A>&nbsp;|&nbsp;<A HREF='/config'>Config</A>"
"</P>"
"<TABLE COLUMNS=2>"
"<TR>"
  "<TD CLASS='LABEL'>IP Address</TD>"
  "<TD><A HREF='http://" + ip + "'>" + ip + "</A> (" + ssid + ")</TD>"
"</TR>"
"<TR>"
  "<TD CLASS='LABEL'>MAC Address</TD>"
  "<TD>" + String(getMACAddress()) + "</TD>"
"</TR>"
"<TR>"
  "<TD CLASS='LABEL'>Firmware</TD>"
  "<TD>" + String(getVersion(true)) + "</TD>"
"</TR>"
"<TR>"
  "<TD CLASS='LABEL'>Band</TD>"
  "<TD>" + String(getCurrentBand()->bandName) + "</TD>"
"</TR>"
"<TR>"
  "<TD CLASS='LABEL'>Frequency</TD>"
  "<TD>" + freq + String(bandModeDesc[currentMode]) + "</TD>"
"</TR>"
"<TR>"
  "<TD CLASS='LABEL'>Signal Strength</TD>"
  "<TD>" + String(rssi) + "dBuV</TD>"
"</TR>"
"<TR>"
  "<TD CLASS='LABEL'>Signal to Noise</TD>"
  "<TD>" + String(snr) + "dB</TD>"
"</TR>"
"<TR>"
  "<TD CLASS='LABEL'>Battery Voltage</TD>"
  "<TD>" + String(batteryMonitor()) + "V</TD>"
"</TR>"
"</TABLE>"
);
}

static const String webMemoryPage()
{
  String items = "";

  for(int j=0 ; j<MEMORY_COUNT ; j++)
  {
    char text[64];
    sprintf(text, "<TR><TD CLASS='LABEL' WIDTH='10%%'>%02d</TD><TD>", j+1);
    items += text;

    if(!memories[j].freq)
      items += "&nbsp;---&nbsp;</TD></TR>";
    else
    {
      String freq = memories[j].mode == FM?
        String(memories[j].freq / 1000000.0) + "MHz "
      : String(memories[j].freq / 1000.0) + "kHz ";
      items += freq + bandModeDesc[memories[j].mode] + "</TD></TR>";
    }
  }

  return webPage(
"<H1>ATS-Mini Pocket Receiver Memory</H1>"
"<P ALIGN='CENTER'>"
  "<A HREF='/'>Status</A>&nbsp;|&nbsp;<A HREF='/config'>Config</A>"
"</P>"
"<TABLE COLUMNS=2>" + items + "</TABLE>"
);
}

const String webConfigPage()
{
  prefs.begin("network", true, STORAGE_PARTITION);
  String ssid1 = prefs.getString("wifissid1", "");
  String pass1 = prefs.getString("wifipass1", "");
  String ssid2 = prefs.getString("wifissid2", "");
  String pass2 = prefs.getString("wifipass2", "");
  String ssid3 = prefs.getString("wifissid3", "");
  String pass3 = prefs.getString("wifipass3", "");
  prefs.end();

  return webPage(
"<H1>ATS-Mini Config</H1>"
"<P ALIGN='CENTER'>"
  "<A HREF='/'>Status</A>"
  "&nbsp;|&nbsp;<A HREF='/memory'>Memory</A>"
"</P>"
"<FORM ACTION='/setconfig' METHOD='POST'>"
  "<TABLE COLUMNS=2>"
  "<TR><TH COLSPAN=2 CLASS='HEADING'>WiFi Network 1</TH></TR>"
  "<TR>"
    "<TD CLASS='LABEL'>SSID</TD>"
    "<TD>" + webInputField("wifissid1", ssid1) + "</TD>"
  "</TR>"
  "<TR>"
    "<TD CLASS='LABEL'>Password</TD>"
    "<TD>" + webInputField("wifipass1", pass1, true) + "</TD>"
  "</TR>"
  "<TR><TH COLSPAN=2 CLASS='HEADING'>WiFi Network 2</TH></TR>"
  "<TR>"
    "<TD CLASS='LABEL'>SSID</TD>"
    "<TD>" + webInputField("wifissid2", ssid2) + "</TD>"
  "</TR>"
  "<TR>"
    "<TD CLASS='LABEL'>Password</TD>"
    "<TD>" + webInputField("wifipass2", pass2, true) + "</TD>"
  "</TR>"
  "<TR><TH COLSPAN=2 CLASS='HEADING'>WiFi Network 3</TH></TR>"
  "<TR>"
    "<TD CLASS='LABEL'>SSID</TD>"
    "<TD>" + webInputField("wifissid3", ssid3) + "</TD>"
  "</TR>"
  "<TR>"
    "<TD CLASS='LABEL'>Password</TD>"
    "<TD>" + webInputField("wifipass3", pass3, true) + "</TD>"
  "</TR>"
  "<TR><TH COLSPAN=2 CLASS='HEADING'>This Web UI Login Credentials</TH></TR>"
  "<TR>"
    "<TD CLASS='LABEL'>Username</TD>"
    "<TD>" + webInputField("username", loginUsername) + "</TD>"
  "</TR>"
  "<TR>"
    "<TD CLASS='LABEL'>Password</TD>"
    "<TD>" + webInputField("password", loginPassword, true) + "</TD>"
  "</TR>"
  "<TR><TH COLSPAN=2 CLASS='HEADING'>Settings</TH></TR>"
  "<TR>"
    "<TD CLASS='LABEL'>Time Zone</TD>"
    "<TD>"
      "<SELECT NAME='utcoffset'>" + webUtcOffsetSelector() + "</SELECT>"
    "</TD>"
  "</TR>"
  "<TR>"
    "<TD CLASS='LABEL'>Theme</TD>"
    "<TD>"
      "<SELECT NAME='theme'>" + webThemeSelector() + "</SELECT>"
    "</TD>"
  "</TR>"
  "<TR>"
    "<TD CLASS='LABEL'>Reverse Scrolling</TD>"
    "<TD><INPUT TYPE='CHECKBOX' NAME='scroll' VALUE='on'" +
    (scrollDirection<0? " CHECKED ":"") + "></TD>"
  "</TR>"
   "<TR>"
    "<TD CLASS='LABEL'>Zoomed Menu</TD>"
    "<TD><INPUT TYPE='CHECKBOX' NAME='zoom' VALUE='on'" +
    (zoomMenu? " CHECKED ":"") + "></TD>"
  "</TR>"
  "<TR><TH COLSPAN=2 CLASS='HEADING'>"
    "<INPUT TYPE='SUBMIT' VALUE='Save'>"
  "</TH></TR>"
  "</TABLE>"
"</FORM>"
);
}

//
// Helper function to escape JSON string
//
static String jsonEscape(const String &str)
{
  String result = str;
  result.replace("\\", "\\\\");
  result.replace("\"", "\\\"");
  result.replace("\n", "\\n");
  result.replace("\r", "\\r");
  result.replace("\t", "\\t");
  return result;
}

//
// API: GET /api/status - Returns full receiver status in JSON format
//
static String webGetStatusJSON()
{
  String ip = "";
  String ssid = "";
  
  if(WiFi.status()==WL_CONNECTED)
  {
    ip = WiFi.localIP().toString();
    ssid = WiFi.SSID();
  }
  else
  {
    ip = WiFi.softAPIP().toString();
    ssid = String(apSSID);
  }

  // Get current frequency display
  String freq = currentMode == FM?
    String(currentFrequency / 100.0) + " MHz"
  : String(currentFrequency + currentBFO / 1000.0) + " kHz";

  // Get mode string
  const char *modeStr = bandModeDesc[currentMode];

  // Get band name
  const Band *band = getCurrentBand();
  String bandName = String(band->bandName);

  // Get station name if available
  const char *stationName = getStationName();
  String stationNameStr = stationName && *stationName ? String(stationName) : "";

  // Build JSON response
  String json = "{";
  json += "\"ip\":\"" + jsonEscape(ip) + "\",";
  json += "\"ssid\":\"" + jsonEscape(ssid) + "\",";
  json += "\"mac\":\"" + String(getMACAddress()) + "\",";
  json += "\"firmware\":\"" + String(getVersion(true)) + "\",";
  json += "\"band\":\"" + jsonEscape(bandName) + "\",";
  json += "\"frequency\":" + String(currentFrequency) + ",";
  json += "\"frequencyDisplay\":\"" + jsonEscape(freq) + "\",";
  json += "\"mode\":\"" + String(modeStr) + "\",";
  json += "\"modeIndex\":" + String(currentMode) + ",";
  json += "\"bfo\":" + String(currentBFO) + ",";
  json += "\"rssi\":" + String(rssi) + ",";
  json += "\"snr\":" + String(snr) + ",";
  json += "\"battery\":" + String(batteryMonitor()) + ",";
  json += "\"volume\":" + String(volume) + ",";
  // Current settings (for the web control panel)
  const Step *curStep = getCurrentStep();
  const Bandwidth *curBw = getCurrentBandwidth();
  json += "\"step\":\"" + jsonEscape(String(curStep ? curStep->desc : "")) + "\",";
  json += "\"bandwidth\":\"" + jsonEscape(String(curBw ? curBw->desc : "")) + "\",";
  json += "\"squelch\":" + String(currentSquelch) + ",";
  json += "\"brightness\":" + String(currentBrt) + ",";
  json += "\"agc\":" + String(agcNdx) + ",";
  json += "\"theme\":\"" + jsonEscape(String(theme[themeIdx].name)) + "\",";
  json += "\"bandMin\":" + String(band->minimumFreq) + ",";
  json += "\"bandMax\":" + String(band->maximumFreq) + ",";
  json += "\"stationName\":\"" + jsonEscape(stationNameStr) + "\",";
  json += "\"wifiStatus\":" + String(getWiFiStatus()) + "";
  json += "}";

  return json;
}

static void webApiStatus(AsyncWebServerRequest *request)
{
  request->send(200, "application/json", webGetStatusJSON());
}

//
// API: GET/POST /api/seek?dir=next|prev - Seek to next/previous station
//
static void webApiSeek(AsyncWebServerRequest *request)
{
  // Get direction parameter (can be in GET or POST)
  String dirParam = "";
  if(request->hasParam("dir"))
    dirParam = request->getParam("dir")->value();
  else if(request->hasParam("dir", true))
    dirParam = request->getParam("dir", true)->value();

  // Validate direction parameter
  dirParam.toLowerCase();
  if(dirParam != "next" && dirParam != "prev")
  {
    request->send(400, "application/json", "{\"error\":\"Invalid dir parameter. Use 'next' or 'prev'\"}");
    return;
  }

  // Check if seek is supported (not SSB mode)
  if(isSSB())
  {
    request->send(400, "application/json", "{\"error\":\"Seek is not supported in SSB mode\"}");
    return;
  }

  // Get current band information
  const Band *band = getCurrentBand();
  uint16_t freqBeforeSeek = currentFrequency;

  // Determine seek direction: next = +1 (forward), prev = -1 (backward)
  int16_t enc = (dirParam == "next") ? 1 : -1;
  int16_t enca = enc; // Use same direction for accelerated seek

  // Perform seek operation
  // Note: doSeek may block for up to SEEK_TIMEOUT milliseconds
  // In a production scenario, you might want to make this asynchronous
  doSeek(enc, enca);

  // Check if we reached a band boundary and wrap around if needed
  // currentFrequency is updated by doSeek through updateFrequency()
  uint16_t freqAfterSeek = currentFrequency;
  
  // Tolerance for checking if we're at boundary (in kHz for AM/SWB, in 10kHz for FM)
  uint16_t tolerance = (currentMode == FM) ? 5 : 1;
  
  // If seeking forward and reached maximum frequency (or very close to it)
  if(dirParam == "next" && freqAfterSeek >= (band->maximumFreq - tolerance))
  {
    // Wrap around: move to beginning of band and seek from there
    updateFrequency(band->minimumFreq, true);
    doSeek(enc, enca);
  }
  // If seeking backward and reached minimum frequency (or very close to it)
  else if(dirParam == "prev" && freqAfterSeek <= (band->minimumFreq + tolerance))
  {
    // Wrap around: move to end of band and seek from there
    updateFrequency(band->maximumFreq, true);
    doSeek(enc, enca);
  }
  // If frequency didn't change (seek stopped at boundary without finding station)
  else if(freqAfterSeek == freqBeforeSeek)
  {
    // Wrap around and try seeking from opposite side
    if(dirParam == "next")
    {
      updateFrequency(band->minimumFreq, true);
      doSeek(enc, enca);
    }
    else
    {
      updateFrequency(band->maximumFreq, true);
      doSeek(enc, enca);
    }
  }

  // Return updated status after seek
  request->send(200, "application/json", webGetStatusJSON());
}

//
// ---- Control API (ats-mini-pro): tune / mode / band / volume / bandwidth ----
// Reuses the radio action functions (Menu.h). Handlers run in the AsyncTCP task, like
// webApiSeek above. Each returns the full status JSON so the caller sees the result.
//

// Read a parameter from the query string or the POST body.
static String webParam(AsyncWebServerRequest *request, const char *name)
{
  if(request->hasParam(name))       return request->getParam(name)->value();
  if(request->hasParam(name, true)) return request->getParam(name, true)->value();
  return String();
}

// Map dir=up|down|next|prev|+|- to +1 / -1 (0 = missing/invalid).
static int webDir(AsyncWebServerRequest *request)
{
  String d = webParam(request, "dir"); d.toLowerCase();
  if(d == "up" || d == "next" || d == "+") return 1;
  if(d == "down" || d == "prev" || d == "-") return -1;
  return 0;
}

// GET/POST /api/tune?freq=N  — absolute frequency (band units: 10kHz FM, kHz AM/SSB)
static void webApiTune(AsyncWebServerRequest *request)
{
  String f = webParam(request, "freq");
  if(f.length() == 0) { request->send(400, "application/json", "{\"error\":\"missing freq\"}"); return; }
  long freq = f.toInt();
  const Band *band = getCurrentBand();
  if(freq < band->minimumFreq || freq > band->maximumFreq) {
    request->send(400, "application/json", "{\"error\":\"freq out of band range\"}");
    return;
  }
  updateFrequency((int)freq, true);
  prefsRequestSave(SAVE_CUR_BAND);
  request->send(200, "application/json", webGetStatusJSON());
}

// GET/POST /api/mode?dir=up|down
static void webApiMode(AsyncWebServerRequest *request)
{
  int d = webDir(request);
  if(!d) { request->send(400, "application/json", "{\"error\":\"dir must be up|down\"}"); return; }
  doMode(d);
  prefsRequestSave(SAVE_ALL);
  request->send(200, "application/json", webGetStatusJSON());
}

// GET/POST /api/band?dir=up|down  or  ?index=N
static void webApiBand(AsyncWebServerRequest *request)
{
  String idx = webParam(request, "index");
  if(idx.length() > 0) {
    int n = idx.toInt();
    if(n < 0 || n >= getTotalBands()) {
      request->send(400, "application/json", "{\"error\":\"index out of range\"}");
      return;
    }
    selectBand((uint8_t)n);
  } else {
    int d = webDir(request);
    if(!d) { request->send(400, "application/json", "{\"error\":\"dir must be up|down or index=N\"}"); return; }
    doBand(d);
  }
  prefsRequestSave(SAVE_ALL);
  request->send(200, "application/json", webGetStatusJSON());
}

// GET/POST /api/volume?dir=up|down  or  ?level=N (0..63)
static void webApiVolume(AsyncWebServerRequest *request)
{
  String lvl = webParam(request, "level");
  if(lvl.length() > 0) {
    int target = lvl.toInt();
    if(target < 0) target = 0; else if(target > 63) target = 63;
    // doVolume() is relative + clamps; step toward the target.
    for(int guard = 0; volume != target && guard < 64; guard++)
      doVolume(volume < target ? 1 : -1);
  } else {
    int d = webDir(request);
    if(!d) { request->send(400, "application/json", "{\"error\":\"dir must be up|down or level=N\"}"); return; }
    doVolume(d);
  }
  prefsRequestSave(SAVE_ALL);
  request->send(200, "application/json", webGetStatusJSON());
}

// GET/POST /api/bandwidth?dir=up|down
static void webApiBandwidth(AsyncWebServerRequest *request)
{
  int d = webDir(request);
  if(!d) { request->send(400, "application/json", "{\"error\":\"dir must be up|down\"}"); return; }
  doBandwidth(d);
  prefsRequestSave(SAVE_ALL);
  request->send(200, "application/json", webGetStatusJSON());
}

// GET  /api/memory                                  — list non-empty slots
// POST /api/memory?slot=N&action=recall|save|clear  — recall/store/erase a slot
//      (save accepts an optional &name=... , max 9 chars)
static void webApiMemory(AsyncWebServerRequest *request)
{
  String slotStr = webParam(request, "slot");
  if(slotStr.length() == 0) {
    String json = "[";
    bool first = true;
    for(int i = 0; i < MEMORY_COUNT; i++) {
      if(!memories[i].freq) continue;
      char nm[11]; strncpy(nm, memories[i].name, 10); nm[10] = 0;
      json += (first ? "" : ",");
      first = false;
      json += "{\"slot\":" + String(i) +
              ",\"freq\":" + String(memories[i].freq) +
              ",\"band\":" + String(memories[i].band) +
              ",\"mode\":" + String(memories[i].mode) +
              ",\"name\":\"" + jsonEscape(String(nm)) + "\"}";
    }
    json += "]";
    request->send(200, "application/json", json);
    return;
  }

  int slot = slotStr.toInt();
  if(slot < 0 || slot >= MEMORY_COUNT) {
    request->send(400, "application/json", "{\"error\":\"slot out of range 0..98\"}");
    return;
  }

  String action = webParam(request, "action"); action.toLowerCase();
  if(sweepBusy()) {
    request->send(409, "application/json", "{\"error\":\"the radio is scanning\"}");
    return;
  }
  if(action == "recall") {
    if(!tuneToMemory(&memories[slot])) {
      request->send(400, "application/json", "{\"error\":\"memory slot empty or invalid\"}");
      return;
    }
    prefsRequestSave(SAVE_CUR_BAND);
  } else if(action == "save") {
    memories[slot].freq = freqToHz(currentFrequency, currentMode) + currentBFO;
    memories[slot].band = bandIdx;
    memories[slot].mode = currentMode;
    String nm = webParam(request, "name");
    memset(memories[slot].name, 0, sizeof(memories[slot].name));
    strncpy(memories[slot].name, nm.c_str(), sizeof(memories[slot].name) - 1);
    prefsSaveMemory(slot);
  } else if(action == "clear") {
    memories[slot].freq = 0;
    prefsSaveMemory(slot);
  } else {
    request->send(400, "application/json", "{\"error\":\"action must be recall|save|clear\"}");
    return;
  }
  request->send(200, "application/json", webGetStatusJSON());
}

// GET/POST /api/set?name=<setting>&dir=up|down — adjust any named setting by +1/-1.
// Names: step squelch agc avc softmute brightness calibration rds utc fmregion theme ui
//        sleep sleepmode zoom scroll bandwidth volume mode band
static void webApiSet(AsyncWebServerRequest *request)
{
  String name = webParam(request, "name");
  if(name.length() == 0) { request->send(400, "application/json", "{\"error\":\"missing name\"}"); return; }
  int d = webDir(request);
  if(!d) { request->send(400, "application/json", "{\"error\":\"dir must be up|down\"}"); return; }
  name.toLowerCase();
  if(!settingApply(name.c_str(), d)) {
    request->send(400, "application/json", "{\"error\":\"unknown setting name\"}");
    return;
  }
  prefsRequestSave(SAVE_ALL);
  request->send(200, "application/json", webGetStatusJSON());
}

// GET/POST /api/autoscan?clear=0|1  — sweep the current band with the chip's seek and store
// every station found into free memory slots. clear=1 empties all slots first. Returns
// {"found":N}. Blocking (like /api/seek); not available in SSB.
static void webApiAutoscan(AsyncWebServerRequest *request)
{
  if(isSSB()) { request->send(400, "application/json", "{\"error\":\"not available in SSB\"}"); return; }

  if(webParam(request, "clear") == "1")
    for(int i = 0; i < MEMORY_COUNT; i++) memories[i].freq = 0;

  const Band *band = getCurrentBand();
  updateFrequency(band->minimumFreq, true);

  int found = 0;
  uint16_t firstFreq = 0, prevFreq = currentFrequency;
  for(int it = 0; it < 60 && found < 40; it++)
  {
    doSeek(1, 1);                          // hardware seek up to the next station
    uint16_t f = currentFrequency;
    // Stop once the seek wraps back down (past band top) or repeats the first hit.
    if(found > 0 && (f <= prevFreq || f == firstFreq)) break;
    if(found == 0) firstFreq = f;
    prevFreq = f;

    int slot = 0;
    while(slot < MEMORY_COUNT && memories[slot].freq) slot++;
    if(slot >= MEMORY_COUNT) break;
    memories[slot].freq = freqToHz(f, currentMode);
    memories[slot].band = bandIdx;
    memories[slot].mode = currentMode;
    memset(memories[slot].name, 0, sizeof(memories[slot].name));
    prefsSaveMemory(slot);
    found++;
  }

  prefsRequestSave(SAVE_CUR_BAND);
  request->send(200, "application/json", "{\"found\":" + String(found) + "}");
}

// GET /api/screenshot — the device screen as a BMP picture
static void webApiScreenshot(AsyncWebServerRequest *request)
{
  size_t size = 0;
  std::shared_ptr<uint8_t> bmp(uiScreenshot(&size), free);
  if(!bmp) {
    request->send(503, "application/json", "{\"error\":\"screenshot failed\"}");
    return;
  }
  // The buffer lives until the response is destroyed
  request->send(request->beginResponse("image/bmp", size,
    [bmp, size](uint8_t *buf, size_t maxLen, size_t index) -> size_t {
      size_t n = size - index;
      if(n > maxLen) n = maxLen;
      memcpy(buf, bmp.get() + index, n);
      return n;
    }));
}

// GET/POST /api/scan?from=F&step=S&count=N — start a spectrum sweep (band units, as /api/tune)
// GET/POST /api/scan?stop=1               — stop it
// GET      /api/scan?since=K              — progress and the points measured from index K on
static void webApiScan(AsyncWebServerRequest *request)
{
  if(webParam(request, "stop") == "1")
    sweepStop();
  else if(webParam(request, "from").length())
  {
    long from  = webParam(request, "from").toInt();
    long step  = webParam(request, "step").toInt();
    long count = webParam(request, "count").toInt();
    const Band *band = getCurrentBand();
    if(step < 1 || step > 1000 || count < 2 || count > SWEEP_MAX ||
       from < band->minimumFreq || from + step * (count - 1) > band->maximumFreq)
    {
      request->send(400, "application/json", "{\"error\":\"bad scan range\"}");
      return;
    }
    if(!sweepRequest(from, step, count))
    {
      request->send(409, "application/json", "{\"error\":\"the radio is scanning\"}");
      return;
    }
  }

  static const char *states[] = { "idle", "running", "running", "done", "stopped" };
  int done = sweepGetDone();
  long since = webParam(request, "since").toInt();
  if(since < 0 || since > done) since = 0;

  String rssiList, snrList;
  for(int i = since; i < done; i++)
  {
    if(i > since) { rssiList += ','; snrList += ','; }
    rssiList += String(sweepGetRSSI(i));
    snrList  += String(sweepGetSNR(i));
  }

  String json = String("{\"state\":\"") + states[sweepGetState()] + "\"";
  json += ",\"from\":" + String(sweepGetFrom()) + ",\"step\":" + String(sweepGetStep());
  json += ",\"count\":" + String(sweepGetCount()) + ",\"done\":" + String(done);
  json += ",\"since\":" + String(since);
  json += ",\"rssi\":[" + rssiList + "],\"snr\":[" + snrList + "]}";
  request->send(200, "application/json", json);
}
