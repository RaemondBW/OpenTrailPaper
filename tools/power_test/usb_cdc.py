"""Run the built Arduino CDC write method with a virtual stalled host."""
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[2]
source = (root / '.pio/build/t5s3-painter/cdc/USBCDC.cpp').read_text()
write = source[source.index('size_t USBCDC::write(const uint8_t *buffer'):
               source.index('size_t USBCDC::write(uint8_t c)')]
test = r'''
#include <cassert>
#include <cstdint>
#include <cstddef>
using TickType_t = uint32_t;
using BaseType_t = int;
constexpr int taskSCHEDULER_RUNNING=1, MAX_USB_CDC_DEVICES=2, pdPASS=1;
constexpr int portTICK_PERIOD_MS=1, pdTRUE=1;
#define pdMS_TO_TICKS(t) (t)
bool connected=true, isr=false, locked=false;
int running=1;
uint32_t now=UINT32_MAX-8, delays=0, drain=0;
size_t space=0;
bool xPortInIsrContext(){return isr;}
int xTaskGetSchedulerState(){return running;}
uint32_t xTaskGetTickCount(){assert(!isr);return now;}
int xSemaphoreTake(int*, int){assert(!locked);locked=true;return 1;}
int xSemaphoreTakeFromISR(int* p,int*){return xSemaphoreTake(p,0);}
void xSemaphoreGive(int*){assert(locked);locked=false;}
void xSemaphoreGiveFromISR(int* p,int*){xSemaphoreGive(p);}
void vTaskDelay(int t){
    assert(!isr && running && t==1 && delays<100);
    ++now;
    if(++delays==drain) space=64;
}
bool tud_cdc_n_connected(int){return connected;}
size_t tud_cdc_n_write_available(int){return space;}
void tud_cdc_n_write_flush(int){}
size_t tud_cdc_n_write(int,const uint8_t*,size_t n){assert(n<=space);space-=n;return n;}
struct USBCDC {
    int itf=0, tx_timeout_ms=250;
    int* tx_lock=&itf;
    size_t write(const uint8_t*,size_t);
};
''' + write + r'''
int main(){
    USBCDC port;
    uint8_t buf[80]={};
    space=16;
    assert(port.write(buf,80)==16 && delays==25 && !locked);
    delays=0; drain=12;
    assert(port.write(buf,80)==64 && delays==37 && !locked);
    delays=0; drain=4; space=16;
    assert(port.write(buf,80)==80 && delays==4 && !locked);
    delays=0; isr=true;
    assert(port.write(buf,1)==0 && !delays && !locked);
    isr=false; running=0;
    assert(port.write(buf,1)==0 && !delays && !locked);
    connected=false; running=1; space=64;
    assert(port.write(buf,1)==0 && !delays && !locked);
}
'''
with tempfile.TemporaryDirectory() as d:
    binary = Path(d) / 'test'
    subprocess.run(['c++', '-std=c++17', '-x', 'c++', '-', '-o', str(binary)],
                   input=test, text=True, check=True)
    subprocess.run([binary], check=True, timeout=5)
print('CDC stalled TX, tick wrap, progress, ISR and suspended scheduler passed')
