// SPDX-License-Identifier: MIT

/**
 * @file http_ui.c
 * @brief Embedded HTTP/1.1 REST API, SSE live telemetry/log streamer, and generic Sega web dashboard.
 */

#include "http_ui.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

static const char k_dashboard_html[] =
"<!DOCTYPE html><html lang='en'><head><meta charset='utf-8'>"
"<meta name='viewport' content='width=device-width,initial-scale=1'>"
"<title>SEGA // Mega EverDrive PRO Live Bridge</title>"
"<style>"
"*{box-sizing:border-box}body{margin:0;background:#101218;color:#e4e9f2;font:13px/1.45 ui-monospace,SFMono-Regular,Menlo,monospace}"
"header{display:flex;flex-wrap:wrap;gap:12px;align-items:center;justify-content:space-between;padding:12px 18px;background:#171b24;border-bottom:1px solid #2b3344}"
"h1{margin:0;font-size:15px;color:#5cc8ff;letter-spacing:.5px}.pill{padding:3px 9px;border-radius:12px;background:#222836;border:1px solid #394359;font-size:12px}"
".ok{color:#6ee7b7;border-color:#256b4d}.warn{color:#fca5a5;border-color:#7c2d2d}"
"main{display:grid;grid-template-columns:repeat(auto-fit,minmax(320px,1fr));gap:14px;padding:14px}"
"section{background:#161a22;border:1px solid #2a3140;border-radius:6px;padding:12px}"
"h2{margin:0 0 10px;font-size:12px;color:#5cc8ff;text-transform:uppercase;letter-spacing:.7px;border-bottom:1px solid #262d3c;padding-bottom:6px}"
".kv{display:grid;grid-template-columns:130px 1fr;gap:4px 8px}.k{color:#8b97ae}"
".bar{height:10px;background:#222836;border-radius:3px;overflow:hidden;margin:2px 0 6px}.fill{height:100%;background:#3b82f6;transition:width .15s}"
".tiles{display:grid;grid-template-columns:repeat(3,1fr);gap:6px;margin:8px 0}.tile{background:#11141b;border:1px solid #283040;border-radius:4px;padding:6px;font-size:12px}"
".row{display:flex;flex-wrap:wrap;gap:8px;align-items:center;margin:6px 0}"
"button,select,input{background:#1f2532;color:#e4e9f2;border:1px solid #3c465d;border-radius:4px;padding:5px 9px;font:inherit}"
"button{cursor:pointer}button:hover{border-color:#5cc8ff;color:#5cc8ff}"
"pre{background:#0e1117;padding:8px;border-radius:4px;border:1px solid #242b3a;overflow:auto;max-height:175px;margin:6px 0}"
"</style></head><body>"
"<header><div><h1 id='ttl'>SEGA // MEGA EVERDRIVE PRO BRIDGE</h1></div>"
"<div class='row'><span id='conn' class='pill warn'>DISCONNECTED</span>"
"<span id='plat' class='pill'>PLAT: --</span>"
"<span id='mbx' class='pill'>MBX: ----</span>"
"<span id='fps' class='pill'>FPS: --</span>"
"<input id='tok' type='password' placeholder='Optional API Token' size='16'></div></header>"
"<main>"
"<section><h2>4-CPU &amp; Frame Telemetry</h2>"
"<div class='kv'><span class='k'>Scene / Flags</span><span id='st'>--</span>"
"<span class='k'>Master SH-2</span><span id='m_lbl'>--</span></div><div class='bar'><div id='m_bar' class='fill'></div></div>"
"<div class='kv'><span class='k'>Slave SH-2</span><span id='s_lbl'>--</span></div><div class='bar'><div id='s_bar' class='fill'></div></div>"
"<div class='kv'><span class='k'>68000 / Z80</span><span id='mz_lbl'>--</span>"
"<span class='k'>Core Phases (us)</span><span id='ph'>--</span>"
"<span class='k'>User Phases (us)</span><span id='up'>--</span>"
"<span class='k'>RAM / Stack / Bank</span><span id='mem'>--</span>"
"<span class='k'>HB / Pad1 / Pad2</span><span id='hw'>--</span>"
"<span class='k'>VDC / Fault</span><span id='vdc'>--</span></div>"
"<div class='tiles' id='ut'></div>"
"<div class='row'><button onclick=\"cmd({op:'ping'})\">Ping</button>"
"<button onclick=\"cmd({op:'stream',enable:1,div:6})\">Stream 10Hz</button>"
"<button onclick=\"cmd({op:'stream',enable:1,div:1})\">Stream 60Hz</button>"
"<button onclick=\"cmd({op:'stream',enable:0,div:6})\">Pause Stream</button></div>"
"</section>"
"<section><h2>Live Remote Debugger &amp; Peek</h2>"
"<div class='row'>Scene: <input id='sc' type='number' min='0' max='255' value='1' style='width:58px'>"
" Sub: <input id='ss' type='number' min='0' max='255' value='0' style='width:54px'>"
"<button onclick=\"cmd({op:'scene',scene:+sc.value,sub:+ss.value})\">Set Scene</button></div>"
"<div class='row'>Flag Bit (0..15): <input id='fb' type='number' min='0' max='15' value='2' style='width:52px'>"
"<button onclick=\"cmd({op:'flag',bit:+fb.value,value:1})\">Flag On</button>"
"<button onclick=\"cmd({op:'flag',bit:+fb.value,value:0})\">Flag Off</button></div>"
"<div class='row'>Poke U16 Id: <input id='pkid' type='number' min='0' max='65535' value='0' style='width:56px'>"
" Val: <input id='pkv' type='number' min='0' max='65535' value='0' style='width:68px'>"
"<button onclick=\"cmd({op:'poke',id:+pkid.value,value:+pkv.value})\">Poke</button></div>"
"<div class='row'>User Op (0..127): <input id='uop' type='number' min='0' max='255' value='0' style='width:56px'>"
" A0: <input id='ua0' type='number' min='0' max='255' value='0' style='width:48px'>"
" A1: <input id='ua1' type='number' min='0' max='255' value='0' style='width:48px'>"
"<button onclick=\"cmd({op:'user',id:+uop.value,a0:+ua0.value,a1:+ua1.value,a2:0,a3:0})\">Send User</button></div>"
"<div class='row'>Virtual Pad Mask: <input id='pm' value='0x0000' size='8'>"
" TTL: <input id='pt' type='number' min='0' max='120' value='8' style='width:52px'>"
"<button onclick=\"cmd({op:'vpad',mask:+pm.value,ttl:+pt.value,port:0})\">Inject Pad1</button></div>"
"<div class='row'>Memory Peek: <input id='pa' value='0x06000000' size='11'>"
"<button onclick=\"cmd({op:'peek',addr:pa.value})\">Peek 32B</button></div>"
"<pre id='peekout'>No memory peek yet.</pre>"
"</section>"
"<section><h2>ROM Flasher, Reset &amp; Live Log</h2>"
"<div class='row'><input id='romf' type='file' accept='.32x,.bin,.md,.gen'></div>"
"<div class='row'><label><input id='hardrst' type='checkbox' checked> Hard B2 Reset (32X)</label>"
"<label><input id='patch0' type='checkbox'> Fast Code-Only Patch (&lt;=512 KiB)</label></div>"
"<div class='row'><button onclick='flashRom()'>Flash &amp; Boot</button>"
"<button onclick=\"rst('hard')\">Hard Reset</button><button onclick=\"rst('soft')\">Soft Reset</button>"
"<button onclick=\"rst('off')\">Release Reset</button></div>"
"<div class='bar'><div id='fbar' class='fill' style='width:0%'></div></div>"
"<pre id='log'>Ready.</pre>"
"</section></main>"
"<script>"
"const $=id=>document.getElementById(id);"
"const hdrs=(ct)=>{const h={};if(ct)h['Content-Type']=ct;if($('tok').value)h['Authorization']='Bearer '+$('tok').value;return h;};"
"function log(s){$('log').textContent=s+'\\n'+$('log').textContent.slice(0,2400);}"
"async function cmd(o){const r=await fetch('/api/cmd',{method:'POST',headers:hdrs('application/json'),body:JSON.stringify(o)});log(r.status+' '+await r.text());}"
"async function rst(m){const r=await fetch('/api/reset',{method:'POST',headers:hdrs('application/json'),body:JSON.stringify({mode:m})});log(r.status+' '+await r.text());}"
"async function flashRom(){const f=$('romf').files[0];if(!f){log('Select a ROM file first.');return;}"
"const ep=$('patch0').checked?'/api/patch-code':'/api/flash';"
"const u=ep+'?name='+encodeURIComponent(f.name)+'&hard='+($('hardrst').checked?1:0);"
"$('fbar').style.width='10%';log('Uploading '+f.name+' ('+f.size+' B)...');"
"const r=await fetch(u,{method:'POST',headers:hdrs('application/octet-stream'),body:f});"
"$('fbar').style.width=r.ok?'100%':'0%';log(r.status+' '+await r.text());}"
"function renderTelem(t){const pl=['GENESIS','32X','SEGACD','TOWER'][t.platform]||('PLAT#'+t.platform);"
"$('plat').textContent=pl;$('fps').textContent='FPS: '+t.fps+' ('+t.frame_ms+'ms)';"
"$('st').textContent='Scene '+t.scene_id+' | Flags 0x'+t.flags.toString(16)+' | Seq '+t.seq;"
"$('m_lbl').textContent=t.msh2_pct+'%';$('m_bar').style.width=t.msh2_pct+'%';"
"$('s_lbl').textContent=t.ssh2_pct+'%';$('s_bar').style.width=t.ssh2_pct+'%';"
"$('mz_lbl').textContent=t.m68k_pct+'% / '+t.z80_pct+'%';"
"$('ph').textContent='Sim:'+t.sim_us+' Rnd:'+t.render_us+' Aud:'+t.audio_us+' VBL:'+t.vblank_wait_us;"
"$('up').textContent=(t.phase_us||[]).join(' / ');"
"$('mem').textContent='Free:'+t.ram_free_b+'B Stk:'+t.stack_b+'B Swp:'+t.swaps+'/s B6:'+t.b6+' B7:'+t.b7;"
"$('hw').textContent=t.hb+' / '+t.pad1+' / '+t.pad2+' | CCR '+t.m_ccr+'/'+t.s_ccr;"
"$('ut').innerHTML=(t.user||[]).map((v,i)=>'<div class=tile>u['+i+']: '+v+' (0x'+v.toString(16)+')</div>').join('');}"
"function renderStatus(s){if(s.title){document.title=s.title;$('ttl').textContent=s.title;}"
"const c=$('conn');c.textContent=s.connected?(s.mock?'MOCK READY':'USB CONNECTED'):'DISCONNECTED';"
"c.className='pill '+(s.connected?'ok':'warn');$('mbx').textContent='MBX: '+s.mbx;"
"$('vdc').textContent='5V:'+s.v50+'mV 2.5V:'+s.v25+'mV 1.2V:'+s.v12+'mV Bat:'+s.bat+'mV';if(s.telem)renderTelem(s.telem);}"
"fetch('/api/status').then(r=>r.json()).then(renderStatus);"
"const es=new EventSource('/api/events');"
"es.addEventListener('telem',e=>renderTelem(JSON.parse(e.data)));"
"es.addEventListener('status',e=>renderStatus(JSON.parse(e.data)));"
"es.addEventListener('log',e=>{const d=JSON.parse(e.data);if(d.line)log('[TARGET] '+d.line);});"
"es.addEventListener('mem',e=>{const m=JSON.parse(e.data);$('peekout').textContent=m.addr+' ('+m.len+'B): '+m.hex;});"
"es.addEventListener('flash',e=>{const p=JSON.parse(e.data);if(p.total>0)$('fbar').style.width=Math.round(p.done*100/p.total)+'%';log(p.stage+' '+p.done+'/'+p.total);});"
"</script></body></html>";

/**
 * @brief Releases socket and body buffer resources for an HTTP client slot.
 */
static void close_client(MedProHttpClient *c)
{
    if (!c->in_use) {
        return;
    }
    if (c->fd >= 0) {
        close(c->fd);
    }
    free(c->body_buf);
    memset(c, 0, sizeof(*c));
    c->fd = -1;
}

/**
 * @brief Sends exact byte buffer over a client socket, retrying transiently on EAGAIN/EINTR.
 */
static int send_all(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0u;
    while (off < len) {
        ssize_t n = send(fd, p + off, len - off, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                usleep(1000);
                continue;
            }
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

/**
 * @brief Sends a complete HTTP/1.1 response header and optional body payload.
 */
static void send_http_reply(int fd, int code, const char *status_text,
                            const char *ctype, const void *body, size_t body_len)
{
    char hdr[512];
    int n = snprintf(hdr, sizeof(hdr),
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Length: %zu\r\n"
                     "Access-Control-Allow-Origin: *\r\n"
                     "Cache-Control: no-store\r\n"
                     "Connection: close\r\n\r\n",
                     code, status_text, ctype, body_len);
    if (n > 0) {
        (void)send_all(fd, hdr, (size_t)n);
        if (body && body_len > 0u) {
            (void)send_all(fd, body, body_len);
        }
    }
}

/**
 * @brief Convenience wrapper sending an `application/json` HTTP response.
 */
static void send_json(int fd, int code, const char *status_text, const char *json)
{
    send_http_reply(fd, code, status_text, "application/json", json, strlen(json));
}

void medpro_http_format_telem_json(const MedProTelem *t, char *out, size_t cap)
{
    if (!t || !out || cap == 0u) {
        return;
    }
    snprintf(out, cap,
             "{\"seq\":%u,\"platform\":%u,\"scene_id\":%u,\"flags\":%u,\"fps\":%u,\"frame_ms\":%u,"
             "\"msh2_pct\":%u,\"ssh2_pct\":%u,\"m68k_pct\":%u,\"z80_pct\":%u,"
             "\"sim_us\":%u,\"render_us\":%u,\"audio_us\":%u,\"vblank_wait_us\":%u,"
             "\"phase_us\":[%u,%u,%u,%u],"
             "\"swaps\":%u,\"ram_free_b\":%u,\"stack_b\":%u,"
             "\"b6\":\"0x%02X\",\"b7\":\"0x%02X\",\"m_ccr\":\"0x%02X\",\"s_ccr\":\"0x%02X\","
             "\"hb\":\"0x%04X\",\"pad1\":\"0x%04X\",\"pad2\":\"0x%04X\","
             "\"fault_vec\":%u,\"timeouts\":%u,\"fault_pc\":\"0x%08X\","
             "\"user\":[%u,%u,%u,%u,%u,%u]}",
             (unsigned)t->seq, (unsigned)t->platform, (unsigned)t->scene_id,
             (unsigned)t->flags, (unsigned)t->fps, (unsigned)t->frame_time_ms,
             (unsigned)t->master_sh2_pct, (unsigned)t->slave_sh2_pct,
             (unsigned)t->m68k_pct, (unsigned)t->z80_pct,
             (unsigned)t->sim_us, (unsigned)t->render_us,
             (unsigned)t->audio_us, (unsigned)t->vblank_wait_us,
             (unsigned)t->phase_us[0], (unsigned)t->phase_us[1],
             (unsigned)t->phase_us[2], (unsigned)t->phase_us[3],
             (unsigned)t->bank_swaps_per_sec,
             (unsigned)t->ram_free_256b * 256u, (unsigned)t->stack_watermark_256b * 256u,
             (unsigned)t->bank_slot6, (unsigned)t->bank_slot7,
             (unsigned)t->master_ccr, (unsigned)t->slave_ccr,
             (unsigned)t->m68k_heartbeat, (unsigned)t->pad1_raw, (unsigned)t->pad2_raw,
             (unsigned)t->fault_vec, (unsigned)t->timeout_count, (unsigned)t->fault_pc,
             (unsigned)t->user[0], (unsigned)t->user[1], (unsigned)t->user[2],
             (unsigned)t->user[3], (unsigned)t->user[4], (unsigned)t->user[5]);
}

void medpro_http_format_mem_json(const MedProMem *m, char *out, size_t cap)
{
    char hex[MEDPRO_MEM_MAX_DATA * 2u + 1u];
    uint8_t i;
    if (!m || !out || cap == 0u) {
        return;
    }
    for (i = 0u; i < m->len && i < MEDPRO_MEM_MAX_DATA; ++i) {
        snprintf(hex + (i * 2u), 3u, "%02X", m->data[i]);
    }
    hex[i * 2u] = '\0';
    snprintf(out, cap, "{\"addr\":\"0x%08X\",\"len\":%u,\"seq\":%u,\"hex\":\"%s\"}",
             m->addr, (unsigned)m->len, (unsigned)m->seq, hex);
}

void medpro_http_format_log_json(const char *line, char *out, size_t cap)
{
    char esc[512];
    size_t i;
    size_t o = 0u;
    if (!line || !out || cap == 0u) {
        return;
    }
    for (i = 0u; line[i] != '\0' && o + 4u < sizeof(esc); ++i) {
        unsigned char ch = (unsigned char)line[i];
        if (ch == '"' || ch == '\\') {
            esc[o++] = '\\';
            esc[o++] = (char)ch;
        } else if (ch >= 0x20u && ch < 0x7Fu) {
            esc[o++] = (char)ch;
        } else if (ch == '\t') {
            esc[o++] = ' ';
        }
    }
    esc[o] = '\0';
    snprintf(out, cap, "{\"line\":\"%.460s\"}", esc);
}

/**
 * @brief Formats full status JSON payload combining hardware info, ports, title, and latest telemetry.
 */
static void format_status_json(const MedProHttpCtx *ctx, const MedProBridgeState *st, char *out, size_t cap)
{
    char telem_buf[1024];
    if (st->has_telem) {
        medpro_http_format_telem_json(&st->last_telem, telem_buf, sizeof(telem_buf));
    } else {
        snprintf(telem_buf, sizeof(telem_buf), "null");
    }
    snprintf(out, cap,
             "{\"title\":\"%.95s\",\"service_name\":\"%.63s\",\"service_type\":\"%.47s\","
             "\"osc_prefix\":\"%.47s\",\"connected\":%s,\"mock\":%s,\"in_menu_or_reset\":%s,"
             "\"device_id\":\"0x%02X\",\"port\":\"%.120s\",\"mbx\":\"0x%04X\","
             "\"v50\":%u,\"v25\":%u,\"v12\":%u,\"bat\":%u,"
             "\"rx_telem\":%u,\"tx_cmd\":%u,\"osc_port\":%u,\"discover_port\":%u,"
             "\"auth_required\":%s,\"telem\":%s}",
             st->title[0] ? st->title : "SEGA // MEGA EVERDRIVE PRO BRIDGE",
             st->service_name, st->service_type,
             st->osc_prefix[0] ? st->osc_prefix : "/sega",
             st->connected ? "true" : "false",
             st->mock_mode ? "true" : "false",
             st->in_menu_or_reset ? "true" : "false",
             (unsigned)st->device_id, st->port_path, (unsigned)st->mbx_word,
             (unsigned)st->vdc.v50_mv, (unsigned)st->vdc.v25_mv,
             (unsigned)st->vdc.v12_mv, (unsigned)st->vdc.bat_mv,
             (unsigned)st->rx_telem_count, (unsigned)st->tx_cmd_count,
             (unsigned)st->osc_port, (unsigned)st->discover_port,
             ctx->token[0] ? "true" : "false", telem_buf);
}

/**
 * @brief Lightweight integer key lookup for flat JSON command bodies.
 */
static int json_get_int(const char *json, const char *key, long *out)
{
    char pat[64];
    const char *p;
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    p = strstr(json, pat);
    if (!p) {
        return 0;
    }
    p = strchr(p + strlen(pat), ':');
    if (!p) {
        return 0;
    }
    ++p;
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    if (*p == '"' || *p == '\'') {
        ++p;
    }
    if (*p != '-' && !isdigit((unsigned char)*p)) {
        return 0;
    }
    *out = strtol(p, NULL, 0);
    return 1;
}

/**
 * @brief Lightweight string key lookup for flat JSON command bodies.
 */
static int json_get_str(const char *json, const char *key, char *out, size_t cap)
{
    char pat[64];
    const char *p;
    const char *q;
    size_t len;
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    p = strstr(json, pat);
    if (!p) {
        return 0;
    }
    p = strchr(p + strlen(pat), ':');
    if (!p) {
        return 0;
    }
    p = strchr(p, '"');
    if (!p) {
        return 0;
    }
    ++p;
    q = strchr(p, '"');
    if (!q) {
        return 0;
    }
    len = (size_t)(q - p);
    if (len >= cap) {
        len = cap - 1u;
    }
    memcpy(out, p, len);
    out[len] = '\0';
    return 1;
}

/**
 * @brief Decodes one URL query string parameter by key.
 */
static int query_get(const char *path, const char *key, char *out, size_t cap)
{
    const char *q = strchr(path, '?');
    size_t klen = strlen(key);
    if (!q) {
        return 0;
    }
    ++q;
    while (*q) {
        const char *amp = strchr(q, '&');
        size_t span = amp ? (size_t)(amp - q) : strlen(q);
        if (span > klen && strncmp(q, key, klen) == 0 && q[klen] == '=') {
            const char *val = q + klen + 1u;
            size_t vlen = span - klen - 1u;
            size_t i = 0u;
            size_t o = 0u;
            while (i < vlen && o + 1u < cap) {
                if (val[i] == '%' && i + 2u < vlen &&
                    isxdigit((unsigned char)val[i + 1u]) && isxdigit((unsigned char)val[i + 2u])) {
                    char hx[3] = { val[i + 1u], val[i + 2u], '\0' };
                    out[o++] = (char)strtoul(hx, NULL, 16);
                    i += 3u;
                } else {
                    out[o++] = (val[i] == '+') ? ' ' : val[i];
                    ++i;
                }
            }
            out[o] = '\0';
            return 1;
        }
        if (!amp) {
            break;
        }
        q = amp + 1;
    }
    return 0;
}

/**
 * @brief Decodes hex-encoded ASCII byte string (ignoring spaces/colons) into binary buffer.
 */
static int hex_decode(const char *hex, uint8_t *out, size_t max_bytes, size_t *out_len)
{
    size_t n = 0u;
    while (*hex && n < max_bytes) {
        while (*hex == ' ' || *hex == '\t' || *hex == ':') {
            ++hex;
        }
        if (!hex[0] || !hex[1]) {
            break;
        }
        if (!isxdigit((unsigned char)hex[0]) || !isxdigit((unsigned char)hex[1])) {
            return -1;
        }
        {
            char b[3] = { hex[0], hex[1], '\0' };
            out[n++] = (uint8_t)strtoul(b, NULL, 16);
        }
        hex += 2;
    }
    *out_len = n;
    return 0;
}

/**
 * @brief Enforces optional Bearer / `X-MedPro-Token` protection on state-mutating HTTP methods.
 */
static int check_auth(const MedProHttpCtx *ctx, const MedProHttpClient *c)
{
    if (ctx->token[0] == '\0') {
        return 1;
    }
    if (strcmp(c->method, "GET") == 0 || strcmp(c->method, "OPTIONS") == 0) {
        return 1;
    }
    return strcmp(c->auth_hdr, ctx->token) == 0;
}

struct FlashProgCtx {
    MedProHttpCtx *http;
    uint32_t       last_pct;
};

/**
 * @brief Emits SSE flash progress events without spamming every 1 KiB block.
 */
static void on_flash_progress(uint32_t done, uint32_t total, const char *stage, void *opaque)
{
    struct FlashProgCtx *fc = (struct FlashProgCtx *)opaque;
    uint32_t pct = (total > 0u) ? (done * 100u / total) : 0u;
    if (pct != fc->last_pct || done == total || done == 0u) {
        char buf[192];
        fc->last_pct = pct;
        snprintf(buf, sizeof(buf), "{\"stage\":\"%.48s\",\"done\":%u,\"total\":%u}",
                 stage ? stage : "upload", (unsigned)done, (unsigned)total);
        medpro_http_broadcast_sse(fc->http, "flash", buf);
    }
}

/**
 * @brief Dispatches a parsed HTTP request across REST, SSE, and HTML dashboard routes.
 */
static void handle_http_request(MedProHttpCtx *ctx, MedProHttpClient *c, MedProHttpDispatch *disp)
{
    char route[256];
    char *qmark;
    char body_str[2048];
    const char *body = "";

    if (!check_auth(ctx, c)) {
        send_json(c->fd, 401, "Unauthorized", "{\"error\":\"unauthorized\"}");
        close_client(c);
        return;
    }

    snprintf(route, sizeof(route), "%.255s", c->path);
    qmark = strchr(route, '?');
    if (qmark) {
        *qmark = '\0';
    }

    if (c->body_buf && c->body_read > 0u && c->body_read < sizeof(body_str)) {
        memcpy(body_str, c->body_buf, c->body_read);
        body_str[c->body_read] = '\0';
        body = body_str;
    }

    if (strcmp(c->method, "GET") == 0 && strcmp(route, "/") == 0) {
        send_http_reply(c->fd, 200, "OK", "text/html; charset=utf-8",
                        k_dashboard_html, sizeof(k_dashboard_html) - 1u);
        close_client(c);
        return;
    }

    if (strcmp(c->method, "GET") == 0 && strcmp(route, "/api/events") == 0) {
        static const char k_sse_hdr[] =
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: text/event-stream\r\n"
            "Cache-Control: no-cache\r\n"
            "Access-Control-Allow-Origin: *\r\n"
            "Connection: keep-alive\r\n\r\n";
        char st_json[1792];
        char sse_msg[1920];
        if (send_all(c->fd, k_sse_hdr, sizeof(k_sse_hdr) - 1u) != 0) {
            close_client(c);
            return;
        }
        c->is_sse = 1;
        format_status_json(ctx, disp->state, st_json, sizeof(st_json));
        snprintf(sse_msg, sizeof(sse_msg), "event: status\ndata: %s\n\n", st_json);
        (void)send_all(c->fd, sse_msg, strlen(sse_msg));
        if (disp->state->has_log && disp->state->last_log[0] != '\0') {
            char ljson[600];
            medpro_http_format_log_json(disp->state->last_log, ljson, sizeof(ljson));
            snprintf(sse_msg, sizeof(sse_msg), "event: log\ndata: %s\n\n", ljson);
            (void)send_all(c->fd, sse_msg, strlen(sse_msg));
        }
        return;
    }

    if (strcmp(c->method, "GET") == 0 && strcmp(route, "/api/status") == 0) {
        char st_json[1792];
        format_status_json(ctx, disp->state, st_json, sizeof(st_json));
        send_json(c->fd, 200, "OK", st_json);
        close_client(c);
        return;
    }

    if (strcmp(c->method, "GET") == 0 && strcmp(route, "/api/telem") == 0) {
        if (!disp->state->has_telem) {
            send_json(c->fd, 200, "OK", "{\"has_telem\":false}");
        } else {
            char tjson[1024];
            medpro_http_format_telem_json(&disp->state->last_telem, tjson, sizeof(tjson));
            send_json(c->fd, 200, "OK", tjson);
        }
        close_client(c);
        return;
    }

    if (strcmp(route, "/api/mbx") == 0) {
        if (strcmp(c->method, "GET") == 0) {
            uint16_t mbx = 0u;
            char resp[64];
            if (ed_mbx_read(disp->ed, &mbx) != 0) {
                send_json(c->fd, 503, "Service Unavailable", "{\"error\":\"mbx read failed\"}");
            } else {
                disp->state->mbx_word = mbx;
                snprintf(resp, sizeof(resp), "{\"mbx\":%u,\"hex\":\"0x%04X\"}", (unsigned)mbx, (unsigned)mbx);
                send_json(c->fd, 200, "OK", resp);
            }
        } else {
            long val = 0;
            if (!json_get_int(body, "value", &val)) {
                send_json(c->fd, 400, "Bad Request", "{\"error\":\"missing value\"}");
            } else if (ed_mbx_write(disp->ed, (uint16_t)val) != 0) {
                send_json(c->fd, 503, "Service Unavailable", "{\"error\":\"mbx write failed\"}");
            } else {
                disp->state->mbx_word = (uint16_t)val;
                send_json(c->fd, 200, "OK", "{\"ok\":true}");
            }
        }
        close_client(c);
        return;
    }

    if (strcmp(route, "/api/mem") == 0) {
        if (strcmp(c->method, "GET") == 0) {
            char addr_s[32] = "0x01000000";
            char len_s[16] = "64";
            uint32_t addr;
            size_t len;
            uint8_t data[256];
            char hex[513];
            char resp[768];
            (void)query_get(c->path, "addr", addr_s, sizeof(addr_s));
            (void)query_get(c->path, "len", len_s, sizeof(len_s));
            addr = (uint32_t)strtoul(addr_s, NULL, 0);
            len = (size_t)strtoul(len_s, NULL, 0);
            if (len == 0u || len > sizeof(data)) {
                len = 64u;
            }
            if (ed_mem_rd(disp->ed, addr, data, len) != 0) {
                char err[320];
                snprintf(err, sizeof(err), "{\"error\":\"%.250s\"}", disp->ed->last_err);
                send_json(c->fd, 400, "Bad Request", err);
            } else {
                size_t i;
                for (i = 0u; i < len; ++i) {
                    snprintf(hex + (i * 2u), 3u, "%02X", data[i]);
                }
                hex[len * 2u] = '\0';
                snprintf(resp, sizeof(resp), "{\"addr\":\"0x%08X\",\"len\":%zu,\"hex\":\"%s\"}",
                         addr, len, hex);
                send_json(c->fd, 200, "OK", resp);
            }
        } else {
            char addr_s[32] = "";
            char hex_s[520] = "";
            uint8_t data[256];
            size_t dlen = 0u;
            if (!json_get_str(body, "addr", addr_s, sizeof(addr_s)) ||
                !json_get_str(body, "hex", hex_s, sizeof(hex_s)) ||
                hex_decode(hex_s, data, sizeof(data), &dlen) != 0 || dlen == 0u) {
                send_json(c->fd, 400, "Bad Request", "{\"error\":\"invalid addr or hex\"}");
            } else if (ed_mem_wr(disp->ed, (uint32_t)strtoul(addr_s, NULL, 0), data, dlen) != 0) {
                char err[320];
                snprintf(err, sizeof(err), "{\"error\":\"%.250s\"}", disp->ed->last_err);
                send_json(c->fd, 400, "Bad Request", err);
            } else {
                send_json(c->fd, 200, "OK", "{\"ok\":true}");
            }
        }
        close_client(c);
        return;
    }

    if (strcmp(c->method, "POST") == 0 && strcmp(route, "/api/fifo") == 0) {
        char hex_s[520] = "";
        char txt_s[256] = "";
        uint8_t raw[256];
        size_t rlen = 0u;
        if (json_get_str(body, "hex", hex_s, sizeof(hex_s))) {
            if (hex_decode(hex_s, raw, sizeof(raw), &rlen) != 0) {
                send_json(c->fd, 400, "Bad Request", "{\"error\":\"bad hex\"}");
                close_client(c);
                return;
            }
        } else if (json_get_str(body, "text", txt_s, sizeof(txt_s))) {
            rlen = strlen(txt_s);
            memcpy(raw, txt_s, rlen);
        }
        if (rlen == 0u || ed_fifo_wr(disp->ed, raw, rlen) != 0) {
            send_json(c->fd, 400, "Bad Request", "{\"error\":\"fifo write failed\"}");
        } else {
            send_json(c->fd, 200, "OK", "{\"ok\":true}");
        }
        close_client(c);
        return;
    }

    if (strcmp(c->method, "POST") == 0 && strcmp(route, "/api/cmd") == 0) {
        char op[48] = "";
        MedProCmd cmd;
        long a0 = 0;
        long a1 = 0;
        long a2 = 0;
        long a3 = 0;
        long val = 0;
        memset(&cmd, 0, sizeof(cmd));
        cmd.version = MEDPRO_WIRE_VER;
        if (!json_get_str(body, "op", op, sizeof(op))) {
            send_json(c->fd, 400, "Bad Request", "{\"error\":\"missing op\"}");
            close_client(c);
            return;
        }
        if (strcmp(op, "ping") == 0) {
            cmd.op = MEDPRO_OP_PING;
        } else if (strcmp(op, "stream") == 0) {
            cmd.op = MEDPRO_OP_SET_STREAM;
            (void)json_get_int(body, "enable", &a0);
            a1 = 6;
            (void)json_get_int(body, "div", &a1);
            cmd.arg[0] = (uint8_t)(a0 ? 1 : 0);
            cmd.arg[1] = (uint8_t)((a1 < 1) ? 1 : ((a1 > 60) ? 60 : a1));
        } else if (strcmp(op, "flag") == 0) {
            cmd.op = MEDPRO_OP_SET_FLAG;
            if (!json_get_int(body, "bit", &a0)) {
                (void)json_get_int(body, "flag", &a0);
            }
            (void)json_get_int(body, "value", &val);
            cmd.arg[0] = (uint8_t)(a0 & 0x0F);
            cmd.arg[1] = (uint8_t)(val ? 1 : 0);
        } else if (strcmp(op, "scene") == 0) {
            cmd.op = MEDPRO_OP_SET_SCENE;
            if (!json_get_int(body, "scene", &a0)) {
                (void)json_get_int(body, "id", &a0);
            }
            (void)json_get_int(body, "sub", &a1);
            cmd.arg[0] = (uint8_t)(a0 & 0xFF);
            cmd.arg[1] = (uint8_t)(a1 & 0xFF);
        } else if (strcmp(op, "vpad") == 0) {
            cmd.op = MEDPRO_OP_VPAD;
            (void)json_get_int(body, "mask", &a0);
            a1 = 4;
            a2 = 0;
            (void)json_get_int(body, "ttl", &a1);
            (void)json_get_int(body, "port", &a2);
            cmd.arg[0] = (uint8_t)(((uint32_t)a0 >> 8) & 0xFFu);
            cmd.arg[1] = (uint8_t)((uint32_t)a0 & 0xFFu);
            cmd.arg[2] = (uint8_t)((a1 < 0) ? 0 : ((a1 > 120) ? 120 : a1));
            cmd.arg[3] = (uint8_t)(a2 ? 1u : 0u);
        } else if (strcmp(op, "peek") == 0) {
            char addr_s[32] = "0x06000000";
            uint32_t addr;
            if (json_get_str(body, "addr", addr_s, sizeof(addr_s))) {
                addr = (uint32_t)strtoul(addr_s, NULL, 0);
            } else if (json_get_int(body, "addr", &val)) {
                addr = (uint32_t)val;
            } else {
                addr = 0x06000000u;
            }
            cmd.op = MEDPRO_OP_PEEK_MEM;
            cmd.arg[0] = (uint8_t)((addr >> 24) & 0xFFu);
            cmd.arg[1] = (uint8_t)((addr >> 16) & 0xFFu);
            cmd.arg[2] = (uint8_t)((addr >> 8) & 0xFFu);
            cmd.arg[3] = (uint8_t)(addr & 0xFFu);
        } else if (strcmp(op, "poke") == 0) {
            uint16_t vid;
            uint16_t pval;
            cmd.op = MEDPRO_OP_POKE_U16;
            (void)json_get_int(body, "id", &a0);
            (void)json_get_int(body, "value", &val);
            vid = (uint16_t)a0;
            pval = (uint16_t)val;
            cmd.arg[0] = (uint8_t)((vid >> 8) & 0xFFu);
            cmd.arg[1] = (uint8_t)(vid & 0xFFu);
            cmd.arg[2] = (uint8_t)((pval >> 8) & 0xFFu);
            cmd.arg[3] = (uint8_t)(pval & 0xFFu);
        } else if (strcmp(op, "user") == 0) {
            (void)json_get_int(body, "id", &val);
            (void)json_get_int(body, "a0", &a0);
            (void)json_get_int(body, "a1", &a1);
            (void)json_get_int(body, "a2", &a2);
            (void)json_get_int(body, "a3", &a3);
            cmd.op = (uint8_t)((val >= (long)MEDPRO_OP_USER_BASE) ? (val & 0xFF) : ((long)MEDPRO_OP_USER_BASE + (val & 0x7F)));
            cmd.arg[0] = (uint8_t)(a0 & 0xFF);
            cmd.arg[1] = (uint8_t)(a1 & 0xFF);
            cmd.arg[2] = (uint8_t)(a2 & 0xFF);
            cmd.arg[3] = (uint8_t)(a3 & 0xFF);
        } else {
            send_json(c->fd, 400, "Bad Request", "{\"error\":\"unknown op\"}");
            close_client(c);
            return;
        }
        if (ed_send_cmd(disp->ed, &cmd) != 0) {
            send_json(c->fd, 503, "Service Unavailable", "{\"error\":\"usb send failed\"}");
        } else {
            disp->state->tx_cmd_count++;
            send_json(c->fd, 200, "OK", "{\"ok\":true}");
        }
        close_client(c);
        return;
    }

    if (strcmp(c->method, "POST") == 0 && strcmp(route, "/api/reset") == 0) {
        char mode_s[16] = "hard";
        uint8_t mode = ED_HOST_RST_HARD;
        if (!query_get(c->path, "mode", mode_s, sizeof(mode_s))) {
            (void)json_get_str(body, "mode", mode_s, sizeof(mode_s));
        }
        if (strcmp(mode_s, "soft") == 0) {
            mode = ED_HOST_RST_SOFT;
        } else if (strcmp(mode_s, "off") == 0) {
            mode = ED_HOST_RST_OFF;
        }
        if (ed_host_reset(disp->ed, mode) != 0) {
            send_json(c->fd, 503, "Service Unavailable", "{\"error\":\"reset failed\"}");
        } else {
            disp->state->in_menu_or_reset = disp->ed->in_menu_or_reset;
            send_json(c->fd, 200, "OK", "{\"ok\":true}");
        }
        close_client(c);
        return;
    }

    if (strcmp(c->method, "POST") == 0 &&
        (strcmp(route, "/api/flash") == 0 || strcmp(route, "/api/patch-code") == 0)) {
        char name[128] = "game.32x";
        char hard_s[8] = "1";
        char patch_s[8] = "0";
        int hard;
        int patch = (strcmp(route, "/api/patch-code") == 0) ? 1 : 0;
        struct FlashProgCtx fc;
        if (!c->body_buf || c->body_read == 0u) {
            send_json(c->fd, 400, "Bad Request", "{\"error\":\"empty rom payload\"}");
            close_client(c);
            return;
        }
        (void)query_get(c->path, "name", name, sizeof(name));
        (void)query_get(c->path, "hard", hard_s, sizeof(hard_s));
        if (!patch && query_get(c->path, "patch", patch_s, sizeof(patch_s))) {
            patch = atoi(patch_s) ? 1 : 0;
        }
        hard = atoi(hard_s);
        fc.http = ctx;
        fc.last_pct = 999u;
        {
            int rc = patch
                ? ed_patch_code_and_run(disp->ed, name, c->body_buf, c->body_read, hard, on_flash_progress, &fc)
                : ed_flash_and_run(disp->ed, name, c->body_buf, c->body_read, NULL, 0u, hard, on_flash_progress, &fc);
            if (rc != 0) {
                char err[320];
                snprintf(err, sizeof(err), "{\"error\":\"%.250s\"}", disp->ed->last_err);
                send_json(c->fd, 500, "Internal Server Error", err);
            } else {
                char ok[256];
                disp->state->in_menu_or_reset = disp->ed->in_menu_or_reset;
                snprintf(ok, sizeof(ok), "{\"ok\":true,\"name\":\"%.120s\",\"bytes\":%zu,\"patch\":%s}",
                         name, c->body_read, patch ? "true" : "false");
                send_json(c->fd, 200, "OK", ok);
            }
        }
        close_client(c);
        return;
    }

    if (strcmp(c->method, "POST") == 0 && strcmp(route, "/api/sd/upload") == 0) {
        char sd_path[192] = "";
        if (!query_get(c->path, "path", sd_path, sizeof(sd_path)) || !c->body_buf) {
            send_json(c->fd, 400, "Bad Request", "{\"error\":\"missing path or body\"}");
        } else if (ed_sd_upload(disp->ed, sd_path, c->body_buf, c->body_read, NULL, NULL) != 0) {
            send_json(c->fd, 500, "Internal Server Error", "{\"error\":\"sd upload failed\"}");
        } else {
            send_json(c->fd, 200, "OK", "{\"ok\":true}");
        }
        close_client(c);
        return;
    }

    if (strcmp(c->method, "GET") == 0 && strcmp(route, "/api/sd/download") == 0) {
        char sd_path[192] = "";
        uint8_t *buf = NULL;
        size_t len = 0u;
        if (!query_get(c->path, "path", sd_path, sizeof(sd_path))) {
            send_json(c->fd, 400, "Bad Request", "{\"error\":\"missing path\"}");
        } else if (ed_sd_download(disp->ed, sd_path, &buf, &len, NULL, NULL) != 0) {
            send_json(c->fd, 404, "Not Found", "{\"error\":\"sd read failed\"}");
        } else {
            send_http_reply(c->fd, 200, "OK", "application/octet-stream", buf, len);
            free(buf);
        }
        close_client(c);
        return;
    }

    send_json(c->fd, 404, "Not Found", "{\"error\":\"not found\"}");
    close_client(c);
}

/**
 * @brief Parses HTTP/1.1 request line and headers into client state and pre-allocates Content-Length buffer.
 */
static int parse_headers(MedProHttpClient *c)
{
    char *end = strstr(c->hdr_buf, "\r\n\r\n");
    char *line;
    if (!end) {
        return 0;
    }
    *end = '\0';
    size_t hdr_bytes = (size_t)(end - c->hdr_buf) + 4u;
    size_t extra = c->hdr_len - hdr_bytes;

    line = c->hdr_buf;
    char *sp1 = strchr(line, ' ');
    char *sp2 = sp1 ? strchr(sp1 + 1, ' ') : NULL;
    if (!sp1 || !sp2) {
        return -1;
    }
    size_t mlen = (size_t)(sp1 - line);
    size_t plen = (size_t)(sp2 - (sp1 + 1));
    if (mlen >= sizeof(c->method)) {
        mlen = sizeof(c->method) - 1u;
    }
    if (plen >= sizeof(c->path)) {
        plen = sizeof(c->path) - 1u;
    }
    memcpy(c->method, line, mlen);
    c->method[mlen] = '\0';
    memcpy(c->path, sp1 + 1, plen);
    c->path[plen] = '\0';

    /* Extract Content-Length and Bearer / X-MedPro-Token authorization credentials. */
    c->content_len = 0u;
    c->auth_hdr[0] = '\0';
    char *cur = strchr(line, '\n');
    while (cur) {
        char *next;
        ++cur;
        next = strchr(cur, '\n');
        if (strncasecmp(cur, "Content-Length:", 15) == 0) {
            unsigned long cl = strtoul(cur + 15, NULL, 10);
            if (cl > MEDPRO_HTTP_MAX_BODY) {
                return -1;
            }
            c->content_len = (size_t)cl;
        } else if (strncasecmp(cur, "X-MedPro-Token:", 15) == 0) {
            const char *v = cur + 15;
            while (*v == ' ' || *v == '\t') {
                ++v;
            }
            size_t len = strcspn(v, "\r\n");
            if (len >= sizeof(c->auth_hdr)) {
                len = sizeof(c->auth_hdr) - 1u;
            }
            memcpy(c->auth_hdr, v, len);
            c->auth_hdr[len] = '\0';
        } else if (strncasecmp(cur, "Authorization:", 14) == 0) {
            const char *v = cur + 14;
            while (*v == ' ' || *v == '\t') {
                ++v;
            }
            if (strncasecmp(v, "Bearer ", 7) == 0) {
                v += 7;
            }
            size_t len = strcspn(v, "\r\n");
            if (len >= sizeof(c->auth_hdr)) {
                len = sizeof(c->auth_hdr) - 1u;
            }
            memcpy(c->auth_hdr, v, len);
            c->auth_hdr[len] = '\0';
        }
        cur = next;
    }

    c->headers_done = 1;
    if (c->content_len > 0u) {
        c->body_buf = (uint8_t *)malloc(c->content_len);
        if (!c->body_buf) {
            return -1;
        }
        if (extra > 0u) {
            size_t cp = (extra < c->content_len) ? extra : c->content_len;
            memcpy(c->body_buf, end + 4, cp);
            c->body_read = cp;
        }
    }
    return 1;
}

int medpro_http_open(MedProHttpCtx *ctx, const char *bind_ip, uint16_t port, const char *token)
{
    struct sockaddr_in sa;
    socklen_t slen = (socklen_t)sizeof(sa);
    int yes = 1;
    int flags;
    int fd;
    size_t i;

    if (!ctx) {
        return -1;
    }
    memset(ctx, 0, sizeof(*ctx));
    ctx->listen_sock = -1;
    for (i = 0u; i < MEDPRO_HTTP_MAX_CLIENTS; ++i) {
        ctx->clients[i].fd = -1;
    }
    if (token && token[0] != '\0') {
        snprintf(ctx->token, sizeof(ctx->token), "%.127s", token);
    }

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    if (!bind_ip || bind_ip[0] == '\0' || strcmp(bind_ip, "0.0.0.0") == 0) {
        sa.sin_addr.s_addr = htonl(INADDR_ANY);
    } else if (inet_pton(AF_INET, bind_ip, &sa.sin_addr) != 1) {
        close(fd);
        return -1;
    }

    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(fd, 16) != 0) {
        close(fd);
        return -1;
    }
    if (getsockname(fd, (struct sockaddr *)&sa, &slen) == 0) {
        ctx->port = ntohs(sa.sin_port);
    } else {
        ctx->port = port;
    }
    flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
    ctx->listen_sock = fd;
    return 0;
}

void medpro_http_close(MedProHttpCtx *ctx)
{
    size_t i;
    if (!ctx) {
        return;
    }
    for (i = 0u; i < MEDPRO_HTTP_MAX_CLIENTS; ++i) {
        close_client(&ctx->clients[i]);
    }
    if (ctx->listen_sock >= 0) {
        close(ctx->listen_sock);
        ctx->listen_sock = -1;
    }
}

void medpro_http_poll(MedProHttpCtx *ctx, MedProHttpDispatch *disp, uint64_t now_ms)
{
    size_t i;

    if (!ctx || ctx->listen_sock < 0 || !disp) {
        return;
    }

    for (;;) {
        struct sockaddr_in peer;
        socklen_t plen = (socklen_t)sizeof(peer);
        int cfd = accept(ctx->listen_sock, (struct sockaddr *)&peer, &plen);
        int slot = -1;
        int flags;
        if (cfd < 0) {
            break;
        }
        for (i = 0u; i < MEDPRO_HTTP_MAX_CLIENTS; ++i) {
            if (!ctx->clients[i].in_use) {
                slot = (int)i;
                break;
            }
        }
        if (slot < 0) {
            send_json(cfd, 503, "Service Unavailable", "{\"error\":\"too many clients\"}");
            close(cfd);
            continue;
        }
        flags = fcntl(cfd, F_GETFL, 0);
        if (flags >= 0) {
            (void)fcntl(cfd, F_SETFL, flags | O_NONBLOCK);
        }
        memset(&ctx->clients[slot], 0, sizeof(ctx->clients[slot]));
        ctx->clients[slot].in_use = 1;
        ctx->clients[slot].fd = cfd;
        ctx->clients[slot].connected_ms = now_ms;
    }

    for (i = 0u; i < MEDPRO_HTTP_MAX_CLIENTS; ++i) {
        MedProHttpClient *c = &ctx->clients[i];
        if (!c->in_use) {
            continue;
        }
        if (c->is_sse) {
            char probe;
            ssize_t r = recv(c->fd, &probe, 1u, 0);
            if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                close_client(c);
            }
            continue;
        }

        if (!c->headers_done) {
            if (c->hdr_len + 1u < sizeof(c->hdr_buf)) {
                ssize_t n = recv(c->fd, c->hdr_buf + c->hdr_len,
                                 sizeof(c->hdr_buf) - 1u - c->hdr_len, 0);
                if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                    close_client(c);
                    continue;
                }
                if (n > 0) {
                    int prc;
                    c->hdr_len += (size_t)n;
                    c->hdr_buf[c->hdr_len] = '\0';
                    prc = parse_headers(c);
                    if (prc < 0) {
                        send_json(c->fd, 400, "Bad Request", "{\"error\":\"bad headers\"}");
                        close_client(c);
                        continue;
                    }
                    if (prc > 0 && c->body_read >= c->content_len) {
                        handle_http_request(ctx, c, disp);
                    }
                }
            } else {
                send_json(c->fd, 431, "Header Too Large", "{\"error\":\"headers too large\"}");
                close_client(c);
            }
        } else {
            while (c->body_read < c->content_len) {
                ssize_t n = recv(c->fd, c->body_buf + c->body_read,
                                 c->content_len - c->body_read, 0);
                if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                    if (n == 0) {
                        close_client(c);
                    }
                    break;
                }
                if (n < 0) {
                    break;
                }
                c->body_read += (size_t)n;
            }
            if (c->in_use && c->body_read >= c->content_len) {
                handle_http_request(ctx, c, disp);
            }
        }
    }
}

void medpro_http_broadcast_sse(MedProHttpCtx *ctx, const char *event_name, const char *json_data)
{
    char msg[1536];
    size_t i;
    int len;

    if (!ctx || !event_name || !json_data) {
        return;
    }
    len = snprintf(msg, sizeof(msg), "event: %.48s\ndata: %.1440s\n\n", event_name, json_data);
    if (len <= 0) {
        return;
    }

    for (i = 0u; i < MEDPRO_HTTP_MAX_CLIENTS; ++i) {
        MedProHttpClient *c = &ctx->clients[i];
        if (c->in_use && c->is_sse) {
            ssize_t n = send(c->fd, msg, (size_t)len, MSG_NOSIGNAL);
            if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                close_client(c);
            }
        }
    }
}
