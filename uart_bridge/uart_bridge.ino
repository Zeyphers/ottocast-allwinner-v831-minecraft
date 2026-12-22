// USB <-> dongle debug UART bridge.
// PCB DEBUG UART holes in order: GND, 16, 17
// Dongle GND -> GND, dongle RX -> GPIO16, dongle TX -> GPIO17.
#define DONGLE_TX_PIN 17  // we receive here (dongle TX)
#define DONGLE_RX_PIN 16  // we send here    (dongle RX)
#define BAUD 115200

void setup() {
  Serial.setRxBufferSize(4096);
  Serial.begin(115200);  // native USB CDC
  Serial1.setRxBufferSize(8192);
  Serial1.begin(BAUD, SERIAL_8N1, DONGLE_TX_PIN, DONGLE_RX_PIN);
}

void loop() {
  while (Serial1.available()) Serial.write(Serial1.read());
  while (Serial.available()) Serial1.write(Serial.read());
}
