/*
 * web_server.c  —  Mongoose HTTP server for SatRotorCtrl
 *
 * Uses Mongoose 7's built-in TCP/IP stack with the native Pico W driver
 * (MG_ENABLE_TCPIP + MG_ENABLE_DRIVER_PICO_W).  No LwIP required.
 *
 * Endpoints:
 *   GET  /            embedded HTML control page
 *   GET  /api/status  JSON rotor state
 *   POST /api/move    body: {"az":<deg>,"el":<deg>}
 *   POST /api/stop
 *   POST /api/park
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "mongoose.h"
#include "web_server.h"

/* -------------------------------------------------------------------------
 * Embedded HTML + JS control page
 * ---------------------------------------------------------------------- */
static const char s_html[] =
"<!DOCTYPE html><html><head>"
"<meta charset='utf-8'>"
"<meta name='viewport' content='width=device-width,initial-scale=1'>"
"<title>SatRotorCtrl</title>"
"<style>"
"*{box-sizing:border-box}"
"body{font-family:sans-serif;margin:0;padding:16px;max-width:440px}"
"h1{font-size:1.25em;margin:0 0 4px}"
"p.sub{color:#666;font-size:.82em;margin:0 0 14px}"
".card{background:#f7f7f7;border-radius:8px;padding:12px 16px;margin-bottom:14px}"
".row{display:flex;justify-content:space-between;margin:4px 0;font-size:.92em}"
".lbl{color:#555}"
".val{font-family:monospace;font-weight:bold}"
".moving{color:#e53935}.idle{color:#388e3c}"
"label{display:block;font-size:.88em;color:#444;margin:10px 0 3px}"
"input[type=number]{width:110px;padding:5px 8px;border:1px solid #ccc;"
"border-radius:4px;font-size:.95em}"
".btns{display:flex;gap:8px;margin-top:14px}"
"button{flex:1;padding:9px 4px;border:none;border-radius:5px;"
"font-size:.95em;cursor:pointer;font-weight:600}"
".bmove{background:#43a047;color:#fff}"
".bstop{background:#e53935;color:#fff}"
".bpark{background:#1e88e5;color:#fff}"
"button:active{opacity:.8}"
"</style></head><body>"
"<h1>SatRotorCtrl</h1>"
"<p class='sub'>Satellite Rotor Controller &mdash; v0.2.0</p>"
"<div class='card' id='card'>"
"<div class='row'><span class='lbl'>Azimuth</span>"
"<span class='val' id='az'>--</span></div>"
"<div class='row'><span class='lbl'>Elevation</span>"
"<span class='val' id='el'>--</span></div>"
"<div class='row'><span class='lbl'>Target AZ / EL</span>"
"<span class='val' id='tgt'>--</span></div>"
"<div class='row'><span class='lbl'>State</span>"
"<span class='val' id='st'>--</span></div>"
"</div>"
"<label>Azimuth &nbsp;(0 &ndash; 360&deg;)</label>"
"<input type='number' id='iaz' min='0' max='360' step='0.1' value='0'>"
"<label>Elevation (0 &ndash; 90&deg;)</label>"
"<input type='number' id='iel' min='0' max='90' step='0.1' value='0'>"
"<div class='btns'>"
"<button class='bmove' onclick='doMove()'>Move</button>"
"<button class='bstop' onclick='doPost(\"/api/stop\")'>Stop</button>"
"<button class='bpark' onclick='doPost(\"/api/park\")'>Park</button>"
"</div>"
"<script>"
"function upd(){"
"fetch('/api/status').then(r=>r.json()).then(d=>{"
"document.getElementById('az').textContent=d.az.toFixed(1)+'\\u00b0';"
"document.getElementById('el').textContent=d.el.toFixed(1)+'\\u00b0';"
"document.getElementById('tgt').textContent="
"d.az_t.toFixed(1)+'\\u00b0 / '+d.el_t.toFixed(1)+'\\u00b0';"
"var s=document.getElementById('st');"
"s.textContent=d.moving?'MOVING':'IDLE';"
"s.className='val '+(d.moving?'moving':'idle');"
"}).catch(()=>{"
"document.getElementById('st').textContent='offline';"
"document.getElementById('st').className='val moving';});}"
"function doMove(){"
"var az=parseFloat(document.getElementById('iaz').value);"
"var el=parseFloat(document.getElementById('iel').value);"
"fetch('/api/move',{method:'POST',"
"headers:{'Content-Type':'application/json'},"
"body:JSON.stringify({az:az,el:el})});}"
"function doPost(u){fetch(u,{method:'POST'});}"
"setInterval(upd,1000);upd();"
"</script></body></html>";

/* -------------------------------------------------------------------------
 * State
 * ---------------------------------------------------------------------- */
static struct mg_mgr                      s_mgr;
static struct mg_tcpip_if                 s_mif;
static struct mg_tcpip_driver_pico_w_data s_driver_data;
static RotorState                        *s_rotor;
static char                               s_ip[20] = "connecting...";

/* -------------------------------------------------------------------------
 * HTTP request handler
 * ---------------------------------------------------------------------- */
static void http_fn(struct mg_connection *c, int ev, void *ev_data)
{
    if (ev != MG_EV_HTTP_MSG) return;
    struct mg_http_message *hm = (struct mg_http_message *)ev_data;

    bool is_post = (mg_strcmp(hm->method, mg_str("POST")) == 0);

    if (mg_match(hm->uri, mg_str("/"), NULL)) {
        mg_http_reply(c, 200, "Content-Type: text/html\r\n", "%s", s_html);

    } else if (mg_match(hm->uri, mg_str("/api/status"), NULL)) {
        mg_http_reply(c, 200,
            "Content-Type: application/json\r\n"
            "Cache-Control: no-cache\r\n"
            "Access-Control-Allow-Origin: *\r\n",
            "{\"az\":%.1f,\"el\":%.1f,\"az_t\":%.1f,\"el_t\":%.1f,\"moving\":%s}\n",
            (double)s_rotor->az_current, (double)s_rotor->el_current,
            (double)s_rotor->az_target,  (double)s_rotor->el_target,
            s_rotor->moving ? "true" : "false");

    } else if (mg_match(hm->uri, mg_str("/api/move"), NULL) && is_post) {
        double az = 0, el = 0;
        mg_json_get_num(hm->body, "$.az", &az);
        mg_json_get_num(hm->body, "$.el", &el);
        if (az >= 0 && az <= 360 && el >= 0 && el <= 90) {
            s_rotor->az_target = (float)az;
            s_rotor->el_target = (float)el;
            s_rotor->moving    = true;
        }
        mg_http_reply(c, 200, "", "OK\n");

    } else if (mg_match(hm->uri, mg_str("/api/stop"), NULL) && is_post) {
        s_rotor->moving = false;
        mg_http_reply(c, 200, "", "OK\n");

    } else if (mg_match(hm->uri, mg_str("/api/park"), NULL) && is_post) {
        s_rotor->az_target = 0.0f;
        s_rotor->el_target = 0.0f;
        s_rotor->moving    = true;
        mg_http_reply(c, 200, "", "OK\n");

    } else {
        mg_http_reply(c, 404, "", "Not found\n");
    }
}

/* -------------------------------------------------------------------------
 * Public API
 * ---------------------------------------------------------------------- */

void web_server_init(RotorState *rotor)
{
    s_rotor = rotor;

    /* Configure WiFi credentials */
    s_driver_data.wifi.ssid = (char *)WIFI_SSID;
    s_driver_data.wifi.pass = (char *)WIFI_PASSWORD;

    /* Set up network interface — ip/mask/gw = 0 → use DHCP */
    s_mif.driver             = &mg_tcpip_driver_pico_w;
    s_mif.driver_data        = &s_driver_data;
    s_mif.recv_queue.size    = 8192;
    s_mif.enable_dhcp_client = true;
    s_mif.mac[0]             = 2;  /* placeholder; driver reads OTP at init */

    mg_mgr_init(&s_mgr);
    mg_tcpip_init(&s_mgr, &s_mif);
    mg_http_listen(&s_mgr, "http://0.0.0.0:80", http_fn, NULL);

    printf("WiFi: connecting to '%s'...\r\n", WIFI_SSID);
    printf("Web:  server listening on port 80\r\n");
}

void web_server_poll(void)
{
    mg_mgr_poll(&s_mgr, 0);

    /* Update IP string once DHCP assigns an address */
    if (s_mif.ip != 0 && s_ip[0] == 'c') {
        uint8_t *b = (uint8_t *)&s_mif.ip;
        snprintf(s_ip, sizeof(s_ip), "%d.%d.%d.%d", b[0], b[1], b[2], b[3]);
        printf("WiFi: connected  IP=%s  http://%s\r\n", s_ip, s_ip);
    }
}

const char *web_server_ip(void)
{
    return s_ip;
}

bool web_server_online(void)
{
    return s_mif.ip != 0;
}
