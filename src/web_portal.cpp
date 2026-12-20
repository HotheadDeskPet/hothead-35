#include "web_portal.h"
#include "config_store.h"
#include "audio_engine.h"
#include "clip_bank.h"
#include "roster_pack.h"
#include "board_pins.h"
#include "screensaver.h"
#include <SD.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Update.h>

static WebServer s_server(80);
static bool s_apActive = false;
static bool s_serverStarted = false;
static uint32_t s_lastReconnectMs = 0;

// Web OTA state
static volatile bool s_otaActive = false;
static bool     s_otaStarted = false;
static String   s_otaError = "";
static size_t   s_otaWritten = 0;
static size_t   s_otaExpected = 0;
static int      s_otaLastPct = -1;
static size_t   s_otaLastUiBytes = 0;

static String htmlEscape(const String& s) {
  String out;
  out.reserve(s.length() + 8);
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '&') out += "&amp;";
    else if (c == '<') out += "&lt;";
    else if (c == '>') out += "&gt;";
    else if (c == '"') out += "&quot;";
    else out += c;
  }
  return out;
}

static void handleRoot() {
  String h = F(
    "<!DOCTYPE html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>Hothead 3.5 Desk Pet Remote</title>"
    "<style>"
    "body{font-family:system-ui,-apple-system,sans-serif;background:#121012;color:#f4edea;margin:0;padding:12px;}"
    ".card{max-width:520px;margin:0 auto 12px;background:#1e191c;border:2px solid #ff3b1f;border-radius:14px;padding:14px;box-shadow:0 8px 30px rgba(255,40,0,.22);}"
    ".card-ota{border-color:#22a06b;box-shadow:0 8px 26px rgba(34,160,107,.18);}"
    "h1{margin:0 0 4px;color:#ff4b2b;font-size:24px;} h2{margin:0 0 6px;color:#4cd995;font-size:18px;} .sub{color:#b8a7a3;font-size:13px;margin-bottom:10px;}"
    "label{display:block;font-size:13px;color:#e6c5bd;margin:10px 0 4px;font-weight:600;}"
    "input,select,textarea{width:100%;box-sizing:border-box;padding:10px;border-radius:8px;border:1px solid #443538;background:#120f11;color:#fff;font-size:14px;font-family:inherit;}"
    "textarea{resize:vertical;}"
    ".row{display:flex;gap:10px;} .row>div{flex:1;}"
    "button{margin-top:14px;padding:12px 16px;border:none;border-radius:10px;font-weight:700;font-size:15px;cursor:pointer;}"
    ".btn-save{background:#ff3b1f;color:#fff;width:100%;}"
    ".btn-ota{background:#188558;color:#fff;width:100%;}"
    ".btn-ota:disabled{opacity:.5;cursor:not-allowed;}"
    ".btn-row{display:flex;gap:10px;margin-top:10px;}"
    ".btn-sec{background:#342a2d;color:#f5e6e1;flex:1;}"
    ".prank-row{display:flex;gap:6px;flex-wrap:wrap;margin-top:6px;}"
    ".prank-row button{margin-top:0;flex:1 1 28%;padding:12px 6px;font-size:14px;color:#fff;border-radius:10px;}"
    ".prank-title{margin-top:14px;font-size:13px;font-weight:700;color:#ffcf5a;letter-spacing:.5px;}"
    ".pill{display:inline-block;padding:4px 9px;border-radius:99px;font-size:12px;background:#2e2224;color:#ff9b70;margin-right:6px;}"
    ".prog-wrap{width:100%;height:18px;background:#120f11;border:1px solid #3c4d44;border-radius:9px;overflow:hidden;margin-top:12px;display:none;}"
    ".prog-bar{height:100%;width:0%;background:linear-gradient(90deg,#188558,#4cd995);transition:width .15s;}"
    "#otamsg{margin-top:8px;font-size:13px;color:#d6ece1;min-height:18px;}"
    "details.card{padding:0;} details.card>summary{cursor:pointer;padding:14px;font-weight:700;font-size:16px;color:#ffb08a;list-style:none;}"
    "details.card>summary::-webkit-details-marker{display:none;}"
    "details.card>summary:before{content:'\\25B6  ';font-size:12px;}"
    "details.card[open]>summary:before{content:'\\25BC  ';font-size:12px;}"
    "details.card>.inner{padding:0 14px 14px;}"
    "details.quick>summary{cursor:pointer;margin-top:14px;font-size:13px;font-weight:700;color:#ffcf5a;letter-spacing:.5px;}"
    ".remote h2{color:#ffcf5a;font-size:20px;margin-bottom:2px;}"
    ".charbtn{margin-top:0!important;flex:1 1 40%!important;padding:16px 6px!important;font-size:17px!important;}"
    "</style></head><body>"
    "<div class='card remote'>"
    "<h1>HOTHEAD 3.5</h1>"
    "<div class='sub'>DESK PET &bull; Live Remote &bull; 4 Characters &bull; 3-Round Fights &bull; Pranks &bull; Screaming Alarm</div>"
  );
  h += "<div style='margin-bottom:6px;'>";
  h += "<span class='pill'>Wi-Fi: " + webPortalGetStatusText() + "</span>";
  h += "<span class='pill'>SD: " + String(g_sdMounted ? "OK" : "NO SD") + "</span>";
  h += "<span class='pill'>Fights: " + String(rosterTotalFightCount()) + "</span>";
  h += "</div>";

  // ---------------- v1.6.5 TOP CARD: LIVE REMOTE CONTROL ----------------
  h += "<h2 style='margin-top:8px;'>LIVE REMOTE CONTROL</h2>";
  h += "<div class='prank-title' style='margin-top:6px;'>CHARACTERS</div>";
  h += "<div class='prank-row'>";
  h += "<button type='button' class='charbtn' style='background:#c84418' onclick=\"doAct('swap_hothead')\">Hothead</button>";
  h += "<button type='button' class='charbtn' style='background:#267648' onclick=\"doAct('swap_chill')\">Chill Guy</button>";
  h += "<button type='button' class='charbtn' style='background:#186c92' onclick=\"doAct('swap_hipster')\">Hipster</button>";
  h += "<button type='button' class='charbtn' style='background:#a62028;color:#ffd860' onclick=\"doAct('swap_grumpy')\">Grumpy</button>";
  h += "</div>";

  h += "<div class='prank-title'>3-ROUND FIGHTS (ALL 6 MATCHUPS)</div>";
  h += "<div class='prank-row'>";
  h += "<button type='button' style='background:#9e361c' onclick=\"doAct('fight_hs')\">Hothead vs Chill Guy</button>";
  h += "<button type='button' style='background:#6c2868' onclick=\"doAct('fight_dm')\">Hipster vs Grumpy</button>";
  h += "<button type='button' style='background:#28548a' onclick=\"doAct('fight_hd')\">Hothead vs Hipster</button>";
  h += "<button type='button' style='background:#962424' onclick=\"doAct('fight_hm')\">Hothead vs Grumpy</button>";
  h += "<button type='button' style='background:#1e6b64' onclick=\"doAct('fight_sd')\">Chill Guy vs Hipster</button>";
  h += "<button type='button' style='background:#80441c' onclick=\"doAct('fight_sm')\">Chill Guy vs Grumpy</button>";
  h += "</div>";

  h += "<div class='prank-title'>PRANKS (TARGETS ACTIVE CHARACTER)</div><div class='prank-row'>";
  h += "<button style='background:#0a78c8' onclick=\"prank('water')\">WATER GUN</button>";
  h += "<button style='background:#e15014' onclick=\"prank('horn')\">AIR HORN</button>";
  h += "<button style='background:#78808c' onclick=\"prank('wrench')\">WRENCH</button>";
  h += "<button style='background:#96282e' onclick=\"prank('splat')\">SPLAT</button>";
  h += "<button style='background:#cd1923' onclick=\"prank('cap')\">CAP FLIP</button>";
  h += "<button style='background:#5a3a20' onclick=\"fetch('/roast',{method:'POST'}).then(r=>r.text()).then(t=>{document.getElementById('prankmsg').textContent='Roast!';})\">TEST ROAST</button>";
  h += "</div><div id='prankmsg' class='sub' style='margin-top:6px'></div>";

  h += "<div class='prank-title'>ALARM</div>";
  h += "<label>Who Screams (test)</label><select id='almChQuick'>";
  {
    static const char* kAlmNamesQ[5] = { "Hothead", "Chill Guy", "Hipster", "Grumpy", "Random" };
    for (int i = 0; i < 5; i++) {
      h += "<option value='" + String(i) + "'" + String(g_cfg.alarmChar == i ? " selected" : "") + ">" + kAlmNamesQ[i] + "</option>";
    }
  }
  h += "</select>";
  h += "<div class='btn-row'><button type='button' class='btn-sec' style='background:#a01818' onclick='testAlm()'>TEST ALARM</button>";
  h += "<button type='button' class='btn-sec' onclick='stopAlm()'>STOP ALARM</button></div>";
  h += "<div id='almMsg' class='sub' style='margin-top:6px'></div>";

  h += "<details class='quick'><summary>QUICK LINES</summary>";
  h += "<div class='prank-row'>";
  h += "<button type='button' style='background:#1c6684' onclick=\"doAct('hipster_hottake')\">Hipster Hot Take</button>";
  h += "<button type='button' style='background:#1a7a78' onclick=\"doAct('hipster_factcheck')\">Hipster Fact Check</button>";
  h += "<button type='button' style='background:#9a2222' onclick=\"doAct('grumpy_rant')\">Grumpy Rant</button>";
  h += "<button type='button' style='background:#223482' onclick=\"doAct('grumpy_grouch')\">Grumpy Grouch</button>";
  h += "<button type='button' style='background:#2d6e4e' onclick=\"doAct('chill_chill')\">Chill Guy Vibes</button>";
  h += "<button type='button' style='background:#785222' onclick=\"doAct('chill_munchies')\">Chill Guy Munchies</button>";
  h += "</div></details>";
  h += "<div id='actStatus' class='sub' style='margin-top:8px;'></div>";
  h += "</div>";

  // ---------------- Collapsible settings ----------------
  h += "<details class='card'><summary>Settings (Wi-Fi, Volume, Screensaver, Alarm Schedule)</summary><div class='inner'>";
  h += "<div class='sub'>Hothead: <b>" + String(clipBankTotalCount()) + "</b> &bull; Chill Guy: <b>" + String(chillTotalClips()) + "</b> &bull; ";
  h += "Hipster: <b>" + String(hipsterTotalClips()) + "</b> &bull; Grumpy: <b>" + String(grumpyTotalClips()) + "</b> clips</div>";
  h += "<form method='POST' action='/save'>";
  h += "<label>Wi-Fi Network (SSID)</label><input name='ssid' value='" + htmlEscape(g_cfg.wifiSsid) + "' placeholder='Your 2.4GHz Wi-Fi name'>";
  h += "<label>Wi-Fi Password</label><input type='password' name='pass' value='" + htmlEscape(g_cfg.wifiPass) + "' placeholder='Wi-Fi password'>";
  h += "<div class='row'><div><label>Weather Latitude</label><input name='wx_lat' value='" + htmlEscape(g_cfg.wxLat) + "' placeholder='e.g. 40.71'></div>";
  h += "<div><label>Weather Longitude</label><input name='wx_lon' value='" + htmlEscape(g_cfg.wxLon) + "' placeholder='e.g. -74.00'></div></div>";
  h += "<label>Weather Place Label (optional)</label><input name='wx_place' maxlength='18' value='" + htmlEscape(g_cfg.wxPlace) + "' placeholder='Shown on the weather screen'>";
  h += "<div class='row'><div><label>Volume (10-100)</label><input type='number' min='10' max='100' name='vol' value='" + String(g_cfg.volume) + "'></div>";
  h += "<div><label>Brightness (15-100)</label><input type='number' min='15' max='100' name='bright' value='" + String(g_cfg.brightness) + "'></div></div>";
  h += "<div class='row'><div><label>Mic Noise Trigger</label><select name='mic_en'><option value='1'" + String(g_cfg.micTrigger ? " selected" : "") + ">ON</option><option value='0'" + String(!g_cfg.micTrigger ? " selected" : "") + ">OFF</option></select></div>";
  h += "<div><label>Mic Sensitivity (1-10)</label><input type='number' min='1' max='10' name='mic_sens' value='" + String(g_cfg.micSens) + "'></div></div>";
  // v1.6.3 Screensaver section
  h += "<hr style='border:0;border-top:1px solid #3a2d30;margin:16px 0;'>";
  h += "<div class='prank-title' style='margin-top:0;color:#ff6a4a;'>SCREENSAVER (v1.6.3)</div>";
  h += "<label>Screensaver Style</label><select name='ss_mode' id='ssMode'>";
  {
    static const char* kSsNames[5] = {
      "Hothead 3.5 Neon Sign", "Stealth Desk Clock", "Bouncing Logo (DVD Style)",
      "Shop Sparks / Garage Matrix", "Custom Uploaded Slideshow (SD Card)"
    };
    for (int i = 0; i < 5; i++) {
      h += "<option value='" + String(i) + "'" + String(g_cfg.ssMode == i ? " selected" : "") + ">" + kSsNames[i] + "</option>";
    }
  }
  h += "</select>";
  h += "<div class='row'><div><label>Idle Timeout</label><select name='ss_min'>";
  {
    static const uint8_t kMins[7] = { 0, 1, 3, 5, 10, 15, 30 };
    for (int i = 0; i < 7; i++) {
      String lbl = (kMins[i] == 0) ? String("Off") : (String(kMins[i]) + (kMins[i] == 1 ? " min" : " min"));
      h += "<option value='" + String(kMins[i]) + "'" + String(g_cfg.ssTimeoutMin == kMins[i] ? " selected" : "") + ">" + lbl + "</option>";
    }
  }
  h += "</select></div>";
  h += "<div><label>Screensaver Brightness (5-100)</label><input type='number' min='5' max='100' name='ss_bright' value='" + String(g_cfg.ssBright) + "'></div></div>";
  h += "<div class='btn-row'><button type='button' class='btn-sec' style='background:#7a1c14' onclick='testSs()'>TEST SCREENSAVER</button></div>";
  h += "<div id='ssTestMsg' class='sub' style='margin-top:6px'></div>";
  // Custom slideshow uploader
  h += "<label>Custom Slideshow Images (saved to SD:/screensaver/)</label>";
  h += "<input type='file' id='ssFile' accept='image/*'>";
  h += "<div class='btn-row'><button type='button' class='btn-sec' onclick='ssUpload()'>UPLOAD SCREENSAVER IMAGE</button></div>";
  h += "<div id='ssUpMsg' class='sub' style='margin-top:6px'></div>";
  h += "<div id='ssList' class='sub' style='margin-top:6px'>SD card: " + String(g_sdMounted ? "mounted" : "NOT MOUNTED") + "</div>";
  // v1.6.4 Screaming Insult Alarm section
  h += "<hr style='border:0;border-top:1px solid #3a2d30;margin:16px 0;'>";
  h += "<div class='prank-title' style='margin-top:0;color:#ff4b2b;'>SCREAMING ALARM SCHEDULE</div>";
  {
    static const char* kAlmNames[5] = { "Hothead", "Chill Guy", "Hipster", "Grumpy", "Random" };
    uint8_t ah = g_cfg.alarmHour % 24, am = g_cfg.alarmMin % 60;
    int h12 = ah % 12; if (h12 == 0) h12 = 12;
    char tbuf[8];
    snprintf(tbuf, sizeof(tbuf), "%02u:%02u", (unsigned)ah, (unsigned)am);
    char pbuf[16];
    snprintf(pbuf, sizeof(pbuf), "%d:%02u %s", h12, (unsigned)am, ah >= 12 ? "PM" : "AM");
    if (g_cfg.alarmEnabled)
      h += "<div style='margin:6px 0;'><span class='pill' style='background:#7a1c14;color:#fff;'>Alarm: ON (" + String(pbuf) + " &bull; " + kAlmNames[g_cfg.alarmChar % 5] + ")</span></div>";
    else
      h += "<div style='margin:6px 0;'><span class='pill'>Alarm: OFF</span></div>";
    h += "<div class='row'><div><label>Alarm</label><select name='alm_en'><option value='0'" + String(!g_cfg.alarmEnabled ? " selected" : "") + ">OFF</option><option value='1'" + String(g_cfg.alarmEnabled ? " selected" : "") + ">ON</option></select></div>";
    h += "<div><label>Alarm Time</label><input type='time' name='alm_time' value='" + String(tbuf) + "'></div></div>";
    h += "<label>Who Screams at You</label><select name='alm_ch' id='almCh'>";
    for (int i = 0; i < 5; i++) {
      h += "<option value='" + String(i) + "'" + String(g_cfg.alarmChar == i ? " selected" : "") + ">" + kAlmNames[i] + "</option>";
    }
    h += "</select>";
  }
  h += "<div class='sub' style='margin-top:4px'>Uses Hothead's onboard clock. On screen: big SHUT UP! and SNOOZE 5M buttons. Auto-stops after 10 min.</div>";

  h += "<button class='btn-save' type='submit'>SAVE &amp; RECONNECT</button></form>";

  h += "<div class='btn-row'>";
  h += "<button class='btn-sec' onclick=\"fetch('/reboot',{method:'POST'}).then(()=>alert('Rebooting Hothead...'))\">REBOOT</button>";
  h += "</div>";
  h += "</div></details>";

  // ---------------- Collapsible OTA ----------------
  h += "<details class='card card-ota'><summary>Firmware Update (Wi-Fi OTA)</summary><div class='inner'>";
  h += F(
        "<h2>FIRMWARE UPDATE (WI-FI OTA)</h2>"
    "<div class='sub'>Upload a <b>Hothead-35-vX.X-app.bin</b> file to update over Wi-Fi (keeps Wi-Fi, touch calibration &amp; all 200 clips). Do NOT upload .factory.bin here.</div>"
    "<input type='file' id='otaFile' accept='.bin'>"
    "<button id='otaBtn' class='btn-ota' onclick='startOta()'>UPLOAD &amp; FLASH FIRMWARE</button>"
    "<div id='progWrap' class='prog-wrap'><div id='progBar' class='prog-bar'></div></div>"
    "<div id='otamsg'></div>"
    "</div></details>"
    "<script>"
    "function prank(t){fetch('/prank?type='+t,{method:'POST'}).then(r=>r.text()).then(x=>{document.getElementById('prankmsg').textContent=x;}).catch(()=>{document.getElementById('prankmsg').textContent='Prank failed';});}"
    "function doAct(c){fetch('/action?cmd='+encodeURIComponent(c),{method:'POST'}).then(r=>r.text()).then(t=>{document.getElementById('actStatus').textContent=t;}).catch(()=>{document.getElementById('actStatus').textContent='Action failed';});}"
    "function startOta(){"
      "var f=document.getElementById('otaFile').files[0];"
      "var msg=document.getElementById('otamsg');"
      "var btn=document.getElementById('otaBtn');"
      "var pw=document.getElementById('progWrap');"
      "var pb=document.getElementById('progBar');"
      "if(!f){msg.style.color='#ff7b6b';msg.textContent='Pick a -app.bin file first!';return;}"
      "if(f.name.indexOf('factory')>=0){msg.style.color='#ff7b6b';msg.textContent='Use the -app.bin file, NOT .factory.bin!';return;}"
      "btn.disabled=true;pw.style.display='block';pb.style.width='0%';msg.style.color='#d6ece1';msg.textContent='Uploading... 0%';"
      "var fd=new FormData();fd.append('firmware',f,f.name);"
      "var xhr=new XMLHttpRequest();"
      "xhr.open('POST','/ota',true);"
      "xhr.upload.onprogress=function(e){if(e.lengthComputable){var p=Math.round((e.loaded/e.total)*100);pb.style.width=p+'%';msg.textContent=(p<100)?('Uploading... '+p+'%'):'Flashing... do not unplug!';}};"
      "xhr.onload=function(){"
        "try{var j=JSON.parse(xhr.responseText);if(xhr.status===200&&j.ok){pb.style.width='100%';msg.style.color='#4cd995';msg.textContent='Rebooting... reconnect in ~10s.';setTimeout(function(){location.reload();},10000);}else{msg.style.color='#ff7b6b';msg.textContent='Error: '+(j.error||xhr.responseText);btn.disabled=false;}}catch(e){msg.style.color='#ff7b6b';msg.textContent='Upload response: '+xhr.responseText;btn.disabled=false;}"
      "};"
      "xhr.onerror=function(){msg.style.color='#ff7b6b';msg.textContent='Network error during OTA upload.';btn.disabled=false;};"
      "xhr.send(fd);"
    "}"
    "</script></body></html>"
  );

  h += "<script>function testSs(){var m=document.getElementById('ssMode').value;fetch('/action?cmd=screensaver&mode='+m,{method:'POST'}).then(r=>r.text()).then(t=>document.getElementById('ssTestMsg').textContent=t+' (tap the screen to wake)');}";
  h += "function ssListRefresh(){fetch('/ss_list').then(r=>r.json()).then(j=>{var d=document.getElementById('ssList');if(!j.sd){d.textContent='No SD card - slideshow needs the microSD.';return;}if(!j.files.length){d.textContent='No images uploaded yet.';return;}d.innerHTML='';j.files.forEach(function(f){var row=document.createElement('div');row.style.cssText='display:flex;justify-content:space-between;align-items:center;margin:4px 0;';var sp=document.createElement('span');sp.textContent=f;var b=document.createElement('button');b.type='button';b.textContent='Delete';b.style.cssText='margin:0;padding:4px 10px;background:#5a2020;color:#fff;font-size:12px;';b.onclick=function(){fetch('/ss_delete?name='+encodeURIComponent(f),{method:'POST'}).then(()=>ssListRefresh());};row.appendChild(sp);row.appendChild(b);d.appendChild(row);});}).catch(()=>{});}";
  h += "function ssUpload(){var fi=document.getElementById('ssFile');var msg=document.getElementById('ssUpMsg');if(!fi.files.length){msg.textContent='Pick an image first.';return;}var file=fi.files[0];var url=URL.createObjectURL(file);var img=new Image();img.onload=function(){var W=480,H=320;var c=document.createElement('canvas');c.width=W;c.height=H;var x=c.getContext('2d');x.fillStyle='#000';x.fillRect(0,0,W,H);var sc=Math.max(W/img.width,H/img.height);var sw=W/sc,sh=H/sc;var sx=(img.width-sw)/2,sy=(img.height-sh)/2;x.drawImage(img,sx,sy,sw,sh,0,0,W,H);URL.revokeObjectURL(url);var d=x.getImageData(0,0,W,H).data;var out=new Uint8Array(W*H*2);for(var i=0,o=0;i<d.length;i+=4){var v=((d[i]&0xF8)<<8)|((d[i+1]&0xFC)<<3)|(d[i+2]>>3);out[o++]=(v>>8)&0xFF;out[o++]=v&0xFF;}var nm=file.name.replace(/\\.[^.]+$/,'').replace(/[^A-Za-z0-9_-]/g,'_').substring(0,24)||'image';nm+='_'+Date.now().toString().slice(-5)+'.rgb565';var fd=new FormData();fd.append('img',new Blob([out],'application/octet-stream'),nm);msg.textContent='Uploading '+nm+'...';fetch('/ss_upload?name='+encodeURIComponent(nm),{method:'POST',body:fd}).then(r=>r.text()).then(t=>{msg.textContent=t;ssListRefresh();}).catch(()=>msg.textContent='Upload failed');};img.onerror=function(){msg.textContent='Could not read that image.';};img.src=url;}";
  h += "function testAlm(){var c=document.getElementById('almChQuick').value;fetch('/action?cmd=test_alarm&char='+c,{method:'POST'}).then(r=>r.text()).then(t=>document.getElementById('almMsg').textContent=t);}";
  h += "function stopAlm(){fetch('/action?cmd=stop_alarm',{method:'POST'}).then(r=>r.text()).then(t=>document.getElementById('almMsg').textContent=t);}";
  h += "setTimeout(ssListRefresh,300);</script>";

  s_server.send(200, "text/html", h);
}



static void handleSave() {

  if (s_server.hasArg("ssid"))     g_cfg.wifiSsid     = s_server.arg("ssid");
  if (s_server.hasArg("pass"))     g_cfg.wifiPass     = s_server.arg("pass");
  if (s_server.hasArg("wx_lat"))   g_cfg.wxLat        = s_server.arg("wx_lat");
  if (s_server.hasArg("wx_lon"))   g_cfg.wxLon        = s_server.arg("wx_lon");
  if (s_server.hasArg("wx_place")) g_cfg.wxPlace      = s_server.arg("wx_place");
  if (s_server.hasArg("vol"))      audioSetVolume(s_server.arg("vol").toInt());
  if (s_server.hasArg("bright"))   g_cfg.brightness   = constrain(s_server.arg("bright").toInt(), 15, 100);
  if (s_server.hasArg("mic_en"))   g_cfg.micTrigger   = (s_server.arg("mic_en") == "1");
  if (s_server.hasArg("mic_sens")) g_cfg.micSens      = constrain(s_server.arg("mic_sens").toInt(), 1, 10);

  if (s_server.hasArg("ss_mode"))   g_cfg.ssMode       = constrain(s_server.arg("ss_mode").toInt(), 0, 4);
  if (s_server.hasArg("ss_min"))    g_cfg.ssTimeoutMin = constrain(s_server.arg("ss_min").toInt(), 0, 120);
  if (s_server.hasArg("ss_bright")) g_cfg.ssBright     = constrain(s_server.arg("ss_bright").toInt(), 5, 100);
  // v1.6.4 Screaming Insult Alarm
  if (s_server.hasArg("alm_en")) g_cfg.alarmEnabled = (s_server.arg("alm_en") == "1");
  if (s_server.hasArg("alm_ch")) g_cfg.alarmChar    = constrain(s_server.arg("alm_ch").toInt(), 0, 4);
  if (s_server.hasArg("alm_time")) {
    String tv = s_server.arg("alm_time");   // "HH:MM"
    int colon = tv.indexOf(':');
    if (colon > 0) {
      g_cfg.alarmHour = constrain(tv.substring(0, colon).toInt(), 0, 23);
      g_cfg.alarmMin  = constrain(tv.substring(colon + 1).toInt(), 0, 59);
    }
  }

  configSave();

  s_server.send(200, "text/html",
    "<html><body style='background:#121012;color:#fff;font-family:sans-serif;padding:24px;'>"
    "<h2 style='color:#ff4b2b;'>Saved!</h2><p>Hothead is applying your settings...</p>"
    "<a href='/' style='color:#ff9b70;'>Back to Setup</a></body></html>");

  if (configHasWifi()) {
    WiFi.mode(s_apActive ? WIFI_AP_STA : WIFI_STA);
    WiFi.begin(g_cfg.wifiSsid.c_str(), g_cfg.wifiPass.c_str());
  }
}

static void handleRoast() {
  audioPlayCategory(CAT_ROAST);
  s_server.send(200, "text/plain", "ROASTED");
}



static void handleAction() {
  String cmd = s_server.hasArg("cmd") ? s_server.arg("cmd") : "";
  cmd.toLowerCase();
  if (cmd.length() == 0) {
    s_server.send(400, "text/plain", "Missing cmd");
    return;
  }
  if (cmd == "screensaver") {
    int m = s_server.hasArg("mode") ? constrain(s_server.arg("mode").toInt(), 0, 4) : -1;
    screensaverQueueTest(m);
    s_server.send(200, "text/plain", "Screensaver started");
    return;
  }
  if (cmd == "test_alarm") {
    int c = s_server.hasArg("char") ? constrain(s_server.arg("char").toInt(), 0, 4) : g_cfg.alarmChar;
    hotheadQueueAlarmTest(c);
    s_server.send(200, "text/plain", "Alarm test started on Hothead's screen");
    return;
  }
  if (cmd == "stop_alarm") {
    hotheadQueueAlarmStop();
    s_server.send(200, "text/plain", "Alarm stopped");
    return;
  }
  hotheadQueueRemoteAction(cmd);
  s_server.send(200, "text/plain", "Queued: " + cmd);
}

static void handlePrank() {
  String type = s_server.hasArg("type") ? s_server.arg("type") : "";
  type.toLowerCase();
  if (type != "water" && type != "horn" && type != "wrench" && type != "splat" && type != "cap") {
    s_server.send(400, "text/plain", "Unknown prank. Use type=water|horn|wrench|splat|cap");
    return;
  }
  hotheadQueueRemotePrank(type);
  s_server.send(200, "text/plain", "Pranked Hothead: " + type + "!");
}


static void handleReboot() {
  s_server.send(200, "text/plain", "REBOOTING");
  delay(300);
  ESP.restart();
}

// ---------------------------------------------------------------------------
// v1.4 Web OTA Upload Handler (POST /ota)
// ---------------------------------------------------------------------------
static void handleOtaUpload() {
  HTTPUpload& upload = s_server.upload();
  if (upload.status == UPLOAD_FILE_START) {
    s_otaActive = true;
    s_otaStarted = false;
    s_otaError = "";
    s_otaWritten = 0;
    s_otaLastPct = -1;
    s_otaLastUiBytes = 0;
    s_otaExpected = (size_t)s_server.header("Content-Length").toInt();
    if (s_otaExpected > 512) s_otaExpected -= 256; // rough multipart overhead
    audioSetOtaPause(true);
    Serial.printf("[OTA] Start: %s (Content-Length ~%u B)\n", upload.filename.c_str(), (unsigned)s_otaExpected);
    hotheadOnOtaProgress(true, 0, "Checking firmware image...");
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    if (s_otaError.length() > 0 || upload.currentSize == 0) return;

    if (!s_otaStarted) {
      // Validate ESP32 app image magic byte (0xE9). Factory images start with 0xFF at 0x0.
      if (upload.buf[0] != 0xE9) {
        s_otaError = "Invalid app binary (first byte is not 0xE9). Upload Hothead-35-Public-vX.Y.Z-app.bin, NOT .factory.bin!";
        Serial.printf("[OTA] REJECTED: first byte=0x%02X\n", upload.buf[0]);
        return;
      }
      if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) {
        s_otaError = String("Update.begin failed: ") + Update.errorString();
        Serial.printf("[OTA] %s\n", s_otaError.c_str());
        return;
      }
      s_otaStarted = true;
    }

    size_t w = Update.write(upload.buf, upload.currentSize);
    if (w != upload.currentSize) {
      s_otaError = String("Flash write error: ") + Update.errorString();
      Serial.printf("[OTA] %s\n", s_otaError.c_str());
      Update.abort();
      s_otaStarted = false;
      return;
    }
    s_otaWritten += w;

    int pct = 0;
    if (s_otaExpected > 0) {
      pct = (int)min<size_t>(99, (s_otaWritten * 100) / s_otaExpected);
    }
    if (pct >= s_otaLastPct + 2 || (s_otaWritten - s_otaLastUiBytes) >= 32768) {
      s_otaLastPct = pct;
      s_otaLastUiBytes = s_otaWritten;
      hotheadOnOtaProgress(true, pct, "Flashing over Wi-Fi... DO NOT UNPLUG!");
    }
  } else if (upload.status == UPLOAD_FILE_END) {
    if (s_otaError.length() == 0 && s_otaStarted) {
      if (Update.end(true)) {
        Serial.printf("[OTA] Success: %u bytes flashed!\n", (unsigned)s_otaWritten);
        hotheadOnOtaProgress(true, 100, "UPDATE COMPLETE! REBOOTING...");
      } else {
        s_otaError = String("Update.end failed: ") + Update.errorString();
        Serial.printf("[OTA] %s\n", s_otaError.c_str());
      }
    } else if (s_otaError.length() == 0) {
      s_otaError = "Empty firmware upload.";
    }
  } else if (upload.status == UPLOAD_FILE_ABORTED) {
    if (s_otaStarted) Update.abort();
    s_otaStarted = false;
    s_otaActive = false;
    s_otaError = "Upload aborted.";
    audioSetOtaPause(false);
    hotheadOnOtaProgress(false, 0, "");
    Serial.println("[OTA] Aborted");
  }
}

static void handleOtaDone() {
  if (s_otaError.length() > 0 || !s_otaStarted) {
    String err = s_otaError.length() ? s_otaError : "OTA update failed.";
    err.replace("\"", "'");
    s_otaActive = false;
    s_otaStarted = false;
    audioSetOtaPause(false);
    hotheadOnOtaProgress(false, 0, "");
    s_server.send(400, "application/json", "{\"ok\":false,\"error\":\"" + err + "\"}");
    return;
  }
  s_server.send(200, "application/json", "{\"ok\":true,\"message\":\"Firmware updated! Rebooting...\"}");
  s_server.client().flush();
  delay(600);
  ESP.restart();
}


// ---------------------------------------------------------------------------
// v1.6.3 Screensaver image upload / list / delete (SD:/screensaver/*.rgb565)
// ---------------------------------------------------------------------------
static File     s_ssFile;
static String   s_ssUploadName = "";
static size_t   s_ssWritten = 0;
static String   s_ssUploadErr = "";

static String ssSanitizeName(String n) {
  int slash = n.lastIndexOf('/');
  if (slash >= 0) n = n.substring(slash + 1);
  slash = n.lastIndexOf('\\');
  if (slash >= 0) n = n.substring(slash + 1);
  String out;
  for (size_t i = 0; i < n.length() && out.length() < 40; i++) {
    char c = n[i];
    if (isalnum((unsigned char)c) || c == '_' || c == '-' || c == '.') out += c;
  }
  String lo = out; lo.toLowerCase();
  if (!lo.endsWith(".rgb565") || out.startsWith(".")) return "";
  return out;
}

static void handleSsUploadChunk() {
  HTTPUpload& up = s_server.upload();
  if (up.status == UPLOAD_FILE_START) {
    s_ssWritten = 0;
    s_ssUploadErr = "";
    String n = s_server.hasArg("name") ? s_server.arg("name") : up.filename;
    s_ssUploadName = ssSanitizeName(n);
    if (!g_sdMounted) { s_ssUploadErr = "No SD card mounted"; return; }
    if (s_ssUploadName.length() == 0) { s_ssUploadErr = "Bad file name"; return; }
    if (g_spiMutex) xSemaphoreTake(g_spiMutex, portMAX_DELAY);
    if (!SD.exists(SS_DIR)) SD.mkdir(SS_DIR);
    String path = String(SS_DIR) + "/" + s_ssUploadName;
    s_ssFile = SD.open(path.c_str(), FILE_WRITE);
    if (g_spiMutex) xSemaphoreGive(g_spiMutex);
    if (!s_ssFile) s_ssUploadErr = "Could not create file on SD";
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (s_ssUploadErr.length() || !s_ssFile) return;
    if (s_ssWritten + up.currentSize > (size_t)SCREEN_W * SCREEN_H * 2) {
      s_ssUploadErr = "File too large";
      return;
    }
    if (g_spiMutex) xSemaphoreTake(g_spiMutex, portMAX_DELAY);
    size_t w = s_ssFile.write(up.buf, up.currentSize);
    if (g_spiMutex) xSemaphoreGive(g_spiMutex);
    if (w != up.currentSize) s_ssUploadErr = "SD write error";
    s_ssWritten += w;
  } else if (up.status == UPLOAD_FILE_END || up.status == UPLOAD_FILE_ABORTED) {
    if (s_ssFile) {
      if (g_spiMutex) xSemaphoreTake(g_spiMutex, portMAX_DELAY);
      s_ssFile.close();
      if (g_spiMutex) xSemaphoreGive(g_spiMutex);
    }
    if (up.status == UPLOAD_FILE_ABORTED) s_ssUploadErr = "Upload aborted";
    if (s_ssUploadErr.length() == 0 && s_ssWritten != (size_t)SCREEN_W * SCREEN_H * 2) {
      s_ssUploadErr = "Wrong size (" + String((unsigned)s_ssWritten) + " bytes, expected " +
                      String((unsigned)(SCREEN_W * SCREEN_H * 2)) + ")";
    }
    if (s_ssUploadErr.length() && s_ssUploadName.length() && g_sdMounted) {
      if (g_spiMutex) xSemaphoreTake(g_spiMutex, portMAX_DELAY);
      SD.remove((String(SS_DIR) + "/" + s_ssUploadName).c_str());
      if (g_spiMutex) xSemaphoreGive(g_spiMutex);
    }
    if (s_ssUploadErr.length() == 0) {
      screensaverNotifyImagesChanged();
      Serial.printf("[SS] Uploaded %s (%u bytes)\n", s_ssUploadName.c_str(), (unsigned)s_ssWritten);
    }
  }
}

static void handleSsUploadDone() {
  if (s_ssUploadErr.length()) s_server.send(400, "text/plain", "Upload failed: " + s_ssUploadErr);
  else s_server.send(200, "text/plain", "Saved " + s_ssUploadName + " to SD:/screensaver/");
}

static void handleSsList() {
  String j = "{\"sd\":" + String(g_sdMounted ? "true" : "false") + ",\"files\":[";
  if (g_sdMounted) {
    if (g_spiMutex) xSemaphoreTake(g_spiMutex, portMAX_DELAY);
    File dir = SD.open(SS_DIR);
    bool first = true;
    if (dir && dir.isDirectory()) {
      File f = dir.openNextFile();
      int count = 0;
      while (f && count < 60) {
        if (!f.isDirectory()) {
          String n = f.name();
          int slash = n.lastIndexOf('/');
          if (slash >= 0) n = n.substring(slash + 1);
          String lo = n; lo.toLowerCase();
          if (lo.endsWith(".rgb565")) {
            if (!first) j += ",";
            j += "\"" + n + "\"";
            first = false;
            count++;
          }
        }
        f.close();
        f = dir.openNextFile();
      }
    }
    if (dir) dir.close();
    if (g_spiMutex) xSemaphoreGive(g_spiMutex);
  }
  j += "]}";
  s_server.send(200, "application/json", j);
}

static void handleSsDelete() {
  String n = ssSanitizeName(s_server.hasArg("name") ? s_server.arg("name") : "");
  if (!g_sdMounted || n.length() == 0) { s_server.send(400, "text/plain", "Bad request"); return; }
  if (g_spiMutex) xSemaphoreTake(g_spiMutex, portMAX_DELAY);
  bool ok = SD.remove((String(SS_DIR) + "/" + n).c_str());
  if (g_spiMutex) xSemaphoreGive(g_spiMutex);
  screensaverNotifyImagesChanged();
  s_server.send(ok ? 200 : 404, "text/plain", ok ? "Deleted " + n : "Not found");
}

static void ensureServerStarted() {
  if (s_serverStarted) return;
  const char* headerKeys[] = { "Content-Length" };
  s_server.collectHeaders(headerKeys, 1);
  s_server.on("/", HTTP_GET, handleRoot);
  s_server.on("/save", HTTP_POST, handleSave);
  s_server.on("/roast", HTTP_POST, handleRoast);
  s_server.on("/prank", HTTP_POST, handlePrank);
  s_server.on("/prank", HTTP_GET, handlePrank);
  s_server.on("/action", HTTP_POST, handleAction);
  s_server.on("/action", HTTP_GET, handleAction);
  s_server.on("/reboot", HTTP_POST, handleReboot);
  s_server.on("/ss_upload", HTTP_POST, handleSsUploadDone, handleSsUploadChunk);
  s_server.on("/ss_list", HTTP_GET, handleSsList);
  s_server.on("/ss_delete", HTTP_POST, handleSsDelete);
  s_server.on("/ss_delete", HTTP_GET, handleSsDelete);
  s_server.on("/ota", HTTP_POST, handleOtaDone, handleOtaUpload);
  s_server.begin();
  s_serverStarted = true;
  Serial.println("[WEB] Config & OTA portal started on port 80");
}

void webPortalInit() {
  WiFi.setHostname("hothead");
  if (configHasWifi()) {
    WiFi.mode(WIFI_STA);
    WiFi.begin(g_cfg.wifiSsid.c_str(), g_cfg.wifiPass.c_str());
    Serial.printf("[WIFI] Connecting to %s...\n", g_cfg.wifiSsid.c_str());
    ensureServerStarted();
  } else {
    WiFi.mode(WIFI_OFF);
    Serial.println("[WIFI] No SSID configured (offline mode; start Setup AP in Settings)");
  }
}

void webPortalStartAP() {
  WiFi.mode(configHasWifi() ? WIFI_AP_STA : WIFI_AP);
  WiFi.softAP("Hothead-Setup");
  s_apActive = true;
  ensureServerStarted();
  Serial.printf("[WIFI] Setup AP active: Hothead-Setup -> http://%s\n",
                WiFi.softAPIP().toString().c_str());
}

void webPortalStopAP() {
  if (!s_apActive) return;
  WiFi.softAPdisconnect(false);
  s_apActive = false;
  if (!configHasWifi()) {
    WiFi.mode(WIFI_OFF);
  } else {
    WiFi.mode(WIFI_STA);
    if (WiFi.status() != WL_CONNECTED) {
      WiFi.begin(g_cfg.wifiSsid.c_str(), g_cfg.wifiPass.c_str());
      Serial.printf("[WIFI] Setup AP stopped; reconnecting to %s...\n", g_cfg.wifiSsid.c_str());
    }
  }
}

void webPortalLoop() {
  if (s_serverStarted) {
    s_server.handleClient();
  }
  if (!s_otaActive && configHasWifi() && WiFi.status() != WL_CONNECTED && millis() - s_lastReconnectMs > 20000) {
    s_lastReconnectMs = millis();
    if (WiFi.getMode() != WIFI_OFF) {
      WiFi.reconnect();
    }
  }
}

bool webPortalIsWifiConnected() {
  return WiFi.status() == WL_CONNECTED;
}

bool webPortalIsApActive() {
  return s_apActive;
}

bool webPortalIsOtaActive() {
  return s_otaActive;
}

String webPortalGetUrl() {
  if (WiFi.status() == WL_CONNECTED) {
    return "http://" + WiFi.localIP().toString();
  }
  if (s_apActive) {
    return "http://" + WiFi.softAPIP().toString();
  }
  return "OFFLINE (Tap Setup AP)";
}

String webPortalGetStatusText() {
  if (WiFi.status() == WL_CONNECTED) return "CONNECTED (" + WiFi.localIP().toString() + ")";
  if (s_apActive) return "AP: Hothead-Setup (192.168.4.1)";
  return "OFFLINE";
}
