#ifndef SMALL_FLASH_DEVICE  // Left out of the small flash devices
#include "spi_debug_html.h"

#include <Arduino.h>
#include "../../lib/ESP32Async-ESPAsyncWebServer/src/ESPAsyncWebServer.h"
#include "../../lib/mcp2515_lite/async_spi_bus.h"
#include "../../lib/mcp2515_lite/async_spi_clock.h"
#include "esp_timer.h"
#include "index_html.h"
#ifdef HW_UNIFIED_S3
#include "../hal/board_config.h"
#endif

/* The counters wrap around at 32 bits, so the page works with differences between two reads a
   second apart, and every rate is over the last second. Reads more than 10 s apart, as after a
   reboot or with the tab hidden, start over instead. Peak and worst wait are cleared by each
   read, so they cover the time since the last one. */
static const char spi_debug_page[] = INDEX_HTML_HEADER INDEX_HTML_NAV_LINK R"rawliteral(<style>
body{background:#000;color:#fff}
.card{background:#303E47;padding:14px 20px;margin-bottom:12px;border-radius:20px;text-align:left;box-sizing:border-box}
.card h3{margin:0 0 2px}.sub{color:#aab4ba;font-size:.85em}
.grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(140px,1fr));gap:8px 14px;margin:12px 0}
.m b{display:block;font-size:1.3em;font-weight:normal}.m span{color:#aab4ba;font-size:.8em}
.tg{border-top:1px solid #505E67;padding-top:10px}label{display:inline-block;cursor:pointer}
.wrap{overflow-x:auto}table{width:100%;border-collapse:collapse;font-size:.9em;margin-top:6px}
th,td{text-align:right;padding:4px 0 4px 10px;white-space:nowrap}
th:first-child,td:first-child{text-align:left;padding-left:0;white-space:normal}
th{color:#aab4ba;font-weight:normal;white-space:normal;vertical-align:bottom}.bad{color:#ff6b6b}#note{color:#ffd166}
@media(max-width:520px){.card{padding:12px 14px}table{font-size:.8em}th,td{padding-left:6px}}
</style>)rawliteral" INDEX_HTML_NAV_START INDEX_HTML_NAV_END R"rawliteral(<div id=cards></div><p id=note></p>
<p class=sub>Rates are over the last second. Timing metrics read a timer at every INT edge and device handover on that bus, which adds a little to its interrupt time; they are off again after a reboot.</p>
<script>
var C={},T,Q=0;
function E(t,c,x){var e=document.createElement(t);if(c)e.className=c;if(x!=null)e.textContent=x;return e}
function D(a,b){return (a-b)>>>0}
function F(v,d){return isFinite(v)?v.toFixed(d):'\u2026'}
function M(p,n){var m=E('div','m'),b=E('b',0,'\u2026');m.appendChild(b);m.appendChild(E('span',0,n));p.appendChild(m);return b}
function note(t){document.getElementById('note').textContent=t}
function card(b){
var c={rows:[]},k=E('div','card'),g=E('div','grid'),t=E('div','grid tg'),l=E('label'),x=E('input'),w=E('div','wrap'),tb=E('table'),hr=E('tr');
k.appendChild(E('h3',0,b.name));
k.appendChild(E('div','sub','SCK '+b.sck+' \u00b7 MOSI '+b.mosi+' \u00b7 MISO '+b.miso));
c.tr=M(g,'Transfers/s');c.kb=M(g,'Throughput, kB/s');c.wc=M(g,'Clocking, % of time');c.av=M(g,'Average transfer, bytes');c.cpu=M(g,'Driver CPU, % of a core');
k.appendChild(g);
x.type='checkbox';l.appendChild(x);l.appendChild(document.createTextNode(' Timing metrics'));k.appendChild(l);
x.onchange=function(){fetch('/spidebugTiming?host='+b.host+'&on='+(x.checked?1:0),{cache:'no-store'}).then(poll,poll)};
c.x=x;
c.busy=M(t,'Busy, % of time');c.pk=M(t,'Busiest 100 ms, % of it');c.ef=M(t,'Clocking \u00f7 busy, %');c.gap=M(t,'Gap per transfer, \u00b5s');
k.appendChild(t);c.t=t;
['Device','Transfers/s','Clocking %','INT edges/s','RX overflows','Ring drops','Worst wait, \u00b5s'].forEach(function(h){hr.appendChild(E('th',0,h))});
tb.appendChild(hr);w.appendChild(tb);k.appendChild(w);c.tb=tb;
document.getElementById('cards').appendChild(k);
return c}
function row(c,i){
var r=c.rows[i],tr,n,k;if(r)return r;
tr=E('tr');n=E('td');r={c:[],n:E('div'),s:E('div','sub')};n.appendChild(r.n);n.appendChild(r.s);tr.appendChild(n);
for(k=0;k<6;k++){r.c.push(E('td'));tr.appendChild(r.c[k])}
c.tb.appendChild(tr);return c.rows[i]=r}
function cnt(td,v){td.textContent=v===null?'\u2013':v;td.className=v>0?'bad':''}
function show(j){j.buses.forEach(function(b){
var c=C[b.host]||(C[b.host]=card(b)),p=c.p,s=p?D(j.t,p.t)/1e6:0,ok=s>0&&s<10,us=s*1e6,
tr=ok?D(b.tr,p.b.tr):NaN,wc=ok?D(b.wc,p.b.wc)/80:NaN,by=ok?D(b.by,p.b.by):NaN,
tm=ok&&b.timing&&p.b.timing&&b.gen==p.b.gen,bz=tm?D(b.busy,p.b.busy):NaN;
c.tr.textContent=F(tr/s,0);c.kb.textContent=F(by/s/1000,1);c.wc.textContent=F(wc/us*100,1);
c.av.textContent=F(by/tr,1);c.cpu.textContent=F(ok?D(b.cpu,p.b.cpu)/(us*j.cpu_mhz)*100:NaN,2);
c.x.checked=!!b.timing;c.t.style.display=b.timing?'':'none';
c.busy.textContent=F(bz/us*100,1);c.pk.textContent=tm?F(b.peak/10,1):'\u2026';
c.ef.textContent=F(wc/bz*100,0);c.gap.textContent=F((bz-wc)/tr,2);
b.dev.forEach(function(d,i){
var r=row(c,i),q=ok&&p.b.dev[i],f=80/d.bc;
r.n.textContent=d.label||d.chip;
r.s.textContent=d.chip+' \u00b7 CS '+d.cs+(d.bc?' \u00b7 '+(f%1?f.toFixed(2):f)+' MHz':'');
r.c[0].textContent=F(q?D(d.tr,q.tr)/s:NaN,0);
r.c[1].textContent=F(q?D(d.wc,q.wc)/80/us*100:NaN,1);
r.c[2].textContent=F(q?D(d.int,q.int)/s:NaN,0);
cnt(r.c[3],d.ovf);cnt(r.c[4],d.drop);
r.c[5].textContent=b.timing?(tm?d.wait:'\u2026'):'\u2013'});
c.p={t:j.t,b:b}})}
function poll(){clearTimeout(T);if(document.hidden||Q)return;Q=1;
fetch('/spidebugData',{cache:'no-store'}).then(function(r){if(!r.ok)throw 'HTTP '+r.status;return r.json()})
.then(function(j){show(j);note('');return 1000},function(e){note('No data from the emulator ('+e+'), retrying');return 5000})
.then(function(ms){Q=0;T=setTimeout(poll,ms)})}
document.addEventListener('visibilitychange',poll);
poll();
</script></body></html>)rawliteral";

bool spi_debug_available() {
  for (int host = SPI2_HOST; host < SOC_SPI_PERIPH_NUM; host++) {
    if (AsyncSpiBus::find((spi_host_device_t)host)) {
      return true;
    }
  }
  return false;
}

static const char* bus_name(spi_host_device_t host) {
#ifdef HW_UNIFIED_S3
  const SpiBus& configured = board_config.spi_buses[host == SPI2_HOST ? 0 : 1];
  if (configured.enabled && !configured.name.empty()) {
    return configured.name.c_str();
  }
#endif
#ifdef CONFIG_IDF_TARGET_ESP32
  return host == SPI2_HOST ? "HSPI (SPI2)" : "VSPI (SPI3)";
#else
  return host == SPI2_HOST ? "FSPI (SPI2)" : "HSPI (SPI3)";
#endif
}

static void add_json_string(String& out, const char* s) {
  static const char hex[] = "0123456789abcdef";
  out += '"';
  for (; *s; s++) {
    const unsigned char c = *s;
    if (c == '"' || c == '\\') {
      out += '\\';
      out += (char)c;
    } else if (c < 0x20) {
      out += "\\u00";
      out += hex[c >> 4];
      out += hex[c & 15];
    } else {
      out += (char)c;
    }
  }
  out += '"';
}

static void add_field(String& out, const char* key, uint32_t value) {
  out += key;
  out += value;
}

void spi_debug_send_page(AsyncWebServerRequest* request) {
  if (!spi_debug_available()) {
    request->send(404, "text/plain", "No SPI bus is in use");
    return;
  }
  request->send(request->beginResponse(200, "text/html", reinterpret_cast<const uint8_t*>(spi_debug_page),
                                       sizeof(spi_debug_page) - 1));
}

// Built with String appends rather than printf: this runs on the 4 KB AsyncTCP task stack.
void spi_debug_send_data(AsyncWebServerRequest* request) {
  if (!spi_debug_available()) {
    request->send(404, "text/plain", "No SPI bus is in use");
    return;
  }
  String out;
  out.reserve(1200);
  add_field(out, "{\"t\":", (uint32_t)esp_timer_get_time());
  add_field(out, ",\"cpu_mhz\":", getCpuFrequencyMhz());
  out += ",\"buses\":[";
  bool first_bus = true;
  for (int host = SPI2_HOST; host < SOC_SPI_PERIPH_NUM; host++) {
    AsyncSpiBus* bus = AsyncSpiBus::find((spi_host_device_t)host);
    if (!bus) {
      continue;
    }
    out += first_bus ? "{" : ",{";
    first_bus = false;
    add_field(out, "\"host\":", host);
    out += ",\"name\":";
    add_json_string(out, bus_name((spi_host_device_t)host));
    out += ",\"sck\":";
    out += bus->sck();
    out += ",\"mosi\":";
    out += bus->mosi();
    out += ",\"miso\":";
    out += bus->miso();
    add_field(out, ",\"timing\":", bus->timing() ? 1 : 0);
    add_field(out, ",\"gen\":", bus->timingGeneration());
    add_field(out, ",\"tr\":", bus->stats.transfers);
    add_field(out, ",\"by\":", bus->stats.bytes);
    add_field(out, ",\"wc\":", bus->stats.wire_cycles);
    add_field(out, ",\"cpu\":", bus->stats.cpu_cycles);
    add_field(out, ",\"busy\":", bus->stats.busy_us);
    add_field(out, ",\"peak\":", __atomic_exchange_n(&bus->stats.peak_permille, 0u, __ATOMIC_RELAXED));
    out += ",\"dev\":[";
    bool first_dev = true;
    for (int i = 0; i < ASYNC_SPI_BUS_MAX_DEVICES; i++) {
      AsyncSpiDevice* dev = bus->device(i);
      if (!dev) {
        continue;
      }
      out += first_dev ? "{\"label\":" : ",{\"label\":";
      first_dev = false;
      add_json_string(out, dev->label ? dev->label : "");
      out += ",\"chip\":";
      add_json_string(out, dev->chip ? dev->chip : "SPI device");
      add_field(out, ",\"cs\":", dev->cs);
      add_field(out, ",\"bc\":", asyncSpiBitCycles(dev->clock_reg));
      add_field(out, ",\"tr\":", dev->stat_transfers);
      add_field(out, ",\"wc\":", dev->stat_wire_cycles);
      add_field(out, ",\"int\":", dev->stat_int_edges);
      if (dev->rx_overflows_monitored) {
        add_field(out, ",\"ovf\":", dev->stat_rx_overflows);
      } else {
        out += ",\"ovf\":null";
      }
      add_field(out, ",\"drop\":", dev->stat_ring_drops);
      add_field(out, ",\"wait\":", __atomic_exchange_n(&dev->stat_max_wait_us, 0u, __ATOMIC_RELAXED));
      out += '}';
    }
    out += "]}";
  }
  out += "]}";
  AsyncWebServerResponse* response = request->beginResponse(200, "application/json", out);
  response->addHeader("Cache-Control", "no-store");
  request->send(response);
}

void spi_debug_set_timing(AsyncWebServerRequest* request) {
  AsyncSpiBus* bus = nullptr;
  if (request->hasParam("host") && request->hasParam("on")) {
    const int host = request->getParam("host")->value().toInt();
    if (host >= SPI2_HOST && host < SOC_SPI_PERIPH_NUM) {
      bus = AsyncSpiBus::find((spi_host_device_t)host);
    }
  }
  if (!bus) {
    request->send(404, "text/plain", "No such SPI bus in use");
    return;
  }
  bus->setTiming(request->getParam("on")->value() == "1");
  request->send(200, "text/plain", "OK");
}

#endif  // SMALL_FLASH_DEVICE
