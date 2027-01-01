#!/usr/bin/env python3
"""Exercise the actual patched MeshCore BLE methods with a fake GAP/server.

Pass the pinned MeshCore checkout as the first argument, or build the Pager first.
The tests check when advertising is refreshed; an actual radio and phone are still
needed to verify the over-the-air name and reconnection.
"""
import ast
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
meshcore = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / '.pio/libdeps/t-lora-pager/MeshCore'
original = (meshcore / 'src/helpers/esp32/SerialBLEInterface.cpp').read_text()
tree = ast.parse((ROOT / 'tools/patch_meshcore.py').read_text())
patch = next(n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name == 'patch_ble_name')
ns = {}
exec(compile(ast.Module(body=[patch], type_ignores=[]), '<BLE name patch>', 'exec'), ns)
patched = ns['patch_ble_name'](original)
try:
    ns['patch_ble_name']('upstream changed')
except SystemExit:
    pass
else:
    raise AssertionError('Changed upstream must fail closed')


def function(signature):
    start = patched.index(signature)
    brace = patched.index('{', start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (patched[end] == '{') - (patched[end] == '}')
        end += 1
    return patched[start:end]


source = r'''
#include <cassert>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <string>
#define BLE_NAME_PREFIX "MeshCore-"
#define ESP_OK 0
#define BLE_DEBUG_PRINTLN(...) do {} while (0)
#define ADVERT_RESTART_DELAY 1000
#define BLE_WRITE_MIN_INTERVAL 60
#define pdTRUE 1
// Arduino provides strlcpy; use a portable implementation for the host test.
#define strlcpy fake_strlcpy
size_t fake_strlcpy(char* dst, const char* src, size_t size) {
    if (size) snprintf(dst, size, "%s", src);
    return strlen(src);
}
static unsigned long now = 0;
unsigned long millis() { return now; }
static const char* nodeName = "Old";
const char* inwBleNodeName() { return nodeName; }
static bool gapFail = false;
static int nameCalls = 0;
static std::string gapName = "MeshCore-Old";
int esp_ble_gap_set_device_name(const char* name) {
    nameCalls++;
    if (gapFail) return 1;
    gapName = name;
    return ESP_OK;
}
struct Advertising {
    int starts = 0, stops = 0;
    std::string advertisedName;
    void stop() { stops++; }
    void start() { starts++; advertisedName = gapName; }
};
struct Server {
    int count = 0;
    Advertising advertising;
    int getConnectedCount() { return count; }
    Advertising* getAdvertising() { return &advertising; }
    void disconnect(int) { assert(false); }
};
struct Service { void start() {} };
struct Tx { void setValue(uint8_t*,size_t) {} void notify() {} };
int xQueueReceive(int, void*, int) { return 0; }
struct Frame { uint8_t len; uint8_t buf[64]; };
struct SerialBLEInterface {
    Server server; Server* pServer=&server;
    Service service; Service* pService=&service;
    Tx tx; Tx* pTxCharacteristic=&tx;
    unsigned long _last_write=0, adv_restart_time=0;
    bool deviceConnected=false, oldDeviceConnected=false, _isEnabled=false;
    Frame send_queue[4];
    int recv_queue=0, send_queue_len=0;
    void clearBuffers() { send_queue_len=0; }
    size_t checkRecvFrame(uint8_t dest[]);
    void enable();
};
''' + 'static char inwBleName[32+16];\n' + function('static bool inwSyncBleName()') + '\n' + (
    function('void SerialBLEInterface::enable()') + '\n'
    + function('size_t SerialBLEInterface::checkRecvFrame(')
) + r'''
int main() {
    SerialBLEInterface ble;
    auto& adv=ble.server.advertising;
    uint8_t frame[64];
    // Boot uses the configured name. Unchanged prefs don't refresh every loop.
    strlcpy(inwBleName, gapName.c_str(), sizeof(inwBleName));
    ble.enable();
    assert(adv.starts==1 && nameCalls==0 && adv.advertisedName=="MeshCore-Old");
    ble.checkRecvFrame(frame);
    assert(adv.starts==1 && nameCalls==0);
    nodeName="New";
    ble.checkRecvFrame(frame);
    assert(adv.starts==2 && adv.stops==1 && adv.advertisedName=="MeshCore-New");
    ble.checkRecvFrame(frame);
    assert(adv.starts==2 && nameCalls==1);
    // Pairing counts as a connection, even before authentication.
    ble.server.count=1;
    nodeName="During pairing";
    ble.checkRecvFrame(frame);
    assert(nameCalls==1 && adv.starts==2);
    // Multiple renames with a connected phone collapse to the newest one.
    ble.deviceConnected=true;
    ble.checkRecvFrame(frame);
    nodeName="During connection";
    ble.checkRecvFrame(frame);
    nodeName="Latest";
    ble.checkRecvFrame(frame);
    assert(nameCalls==1);
    ble.deviceConnected=false;
    ble.server.count=0;
    ble.checkRecvFrame(frame);
    assert(gapName=="MeshCore-Latest" && adv.starts==2);
    now=999;
    ble.checkRecvFrame(frame);
    assert(adv.starts==2);
    now=1000;
    ble.checkRecvFrame(frame);
    assert(adv.starts==3 && adv.advertisedName=="MeshCore-Latest");
    // BLE disabled: no advertising or name update until re-enabled.
    ble._isEnabled=false;
    nodeName="While off";
    ble.checkRecvFrame(frame);
    assert(adv.starts==3 && gapName=="MeshCore-Latest");
    ble.enable();
    assert(adv.starts==4 && adv.advertisedName=="MeshCore-While off");
    // A failed GAP call leaves the prior name and can be retried.
    nodeName="Try again";
    gapFail=true;
    ble.checkRecvFrame(frame);
    assert(adv.starts==4 && gapName=="MeshCore-While off");
    gapFail=false;
    ble.checkRecvFrame(frame);
    assert(adv.starts==5 && adv.advertisedName=="MeshCore-Try again");
    // The complete permitted node name fits without truncation.
    nodeName="1234567890123456789012345678901";
    ble.checkRecvFrame(frame);
    assert(adv.advertisedName==std::string(BLE_NAME_PREFIX)+nodeName);
    puts("BLE name refresh tests passed");
}
'''
with tempfile.TemporaryDirectory() as tmp:
    cpp = Path(tmp) / 'ble_name.cpp'
    exe = Path(tmp) / 'ble_name'
    cpp.write_text(source)
    subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', str(cpp), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
