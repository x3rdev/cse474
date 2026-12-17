const int IR_LED = 4;

void setup() {
  Serial.begin(115200);
  pinMode(IR_LED, OUTPUT);
}

void loop() {
  digitalWrite(IR_LED, HIGH);   // 3.3V on GPIO 4
  Serial.println("LED ON");
  delay(1000);

  digitalWrite(IR_LED, LOW);    // 0V
  Serial.println("LED OFF");
  delay(1000);
}