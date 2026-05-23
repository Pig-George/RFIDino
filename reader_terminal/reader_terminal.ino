/*
 * RFIDino - RFID/NFC Reader & Writer Terminal Firmware
 *
 * Hardware:
 * - Arduino Nano (ATmega328P)
 * - MFRC522 RFID Module
 *
 * Pinout:
 * - RST: D9
 * - SDA(SS): D10
 * - MOSI: D11
 * - MISO: D12
 * - SCK: D13
 * - LED: D7 (Optional, Green)
 * - Buzzer: D6 (Optional)
 *
 * Functionality:
 * 1. Initialize System (Serial, SPI, RFID).
 * 2. Detect Tag & Read UID.
 * 3. Send UID to Serial (for PC/Server processing).
 * 4. (Optional) Read Tag Text Content.
 * 5. Visual/Audio Feedback.
 */

#include <SPI.h>
#include <MFRC522.h>

// --- Pin Definitions ---
#define RST_PIN         9          // Configurable, see typical pin layout above
#define SS_PIN          10         // Configurable, see typical pin layout above

// Optional Feedback Pins (based on common practices/memory)
#define LED_PIN         7          
#define BUZZER_PIN      6

// --- Global Objects ---
MFRC522 mfrc522(SS_PIN, RST_PIN);  // Create MFRC522 instance

// --- Write Mode State ---
bool writeMode = false;
byte ndefBuffer[180]; // Buffer for NDEF message to write (max NTAG213 size)
int ndefSize = 0;
String writeType = ""; // Description of what we are writing

// --- Security Mode State ---
bool protectMode = false;
bool unprotectMode = false; // New Mode: Remove Protection
byte newPassword[4];
bool enableWriteProtection = false; // true = Write Protected, false = Read/Write Protected

// --- Auth State ---
byte currentAuthPwd[4];
bool useAuth = false; // Whether to attempt authentication before read/write

// --- Loop Mode State ---
bool loopMode = false; // If true, retry write until success

// --- Command Queue ---
#define MAX_QUEUE 5
struct QueueItem {
  String cmd;
  String arg;
  bool loop;
};
QueueItem taskQueue[MAX_QUEUE];
int queueHead = 0;
int queueTail = 0;
int queueCount = 0;

void enqueue(String cmd, String arg, bool loop) {
    if (queueCount >= MAX_QUEUE) { Serial.println(F("[ERR] Queue Full")); return; }
    taskQueue[queueTail].cmd = cmd;
    taskQueue[queueTail].arg = arg;
    taskQueue[queueTail].loop = loop;
    queueTail = (queueTail + 1) % MAX_QUEUE;
    queueCount++;
}

void clearQueue() {
    queueHead = 0;
    queueTail = 0;
    queueCount = 0;
}

// --- Card State ---
bool cardActive = false; // Keeps track if card is currently selected and active

void setup() {
  // 1. Initialize Serial Communication
  Serial.begin(9600);
  while (!Serial); // Wait for serial port to connect (needed for some boards)
  
  // 2. Initialize SPI Bus
  SPI.begin();
  
  // 3. Initialize MFRC522
  mfrc522.PCD_Init();
  
  // 4. Initialize Feedback Pins
  pinMode(LED_PIN, OUTPUT);
  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
  digitalWrite(BUZZER_PIN, LOW);
  
  Serial.println(F("System Initialized."));
  printHelp();
}

void loop() {
  // 0. Check Serial Commands
  if (Serial.available() > 0) {
    handleSerialCommand();
  }

  // 0.5 Process Queue if Idle
  if (queueCount > 0 && !writeMode && !protectMode && !unprotectMode) {
      QueueItem item = taskQueue[queueHead];
      queueHead = (queueHead + 1) % MAX_QUEUE;
      queueCount--;
      executeCommand(item.cmd, item.arg, item.loop);
  }

  // Look for new cards (Skip if already active)
  if (!cardActive) {
      if (!mfrc522.PICC_IsNewCardPresent()) {
        return;
      }
    
      // Select one of the cards
      if (!mfrc522.PICC_ReadCardSerial()) {
        return;
      }
      cardActive = true;
  }

  // --- Card Detected ---
  
  // 1. Visual/Audio Feedback (Start)
  digitalWrite(LED_PIN, HIGH);
  tone(BUZZER_PIN, 2000, 100); // 2kHz tone for 100ms
  
  // 2. Process UID
  Serial.print(F("UID Tag: "));
  for (byte i = 0; i < mfrc522.uid.size; i++) {
    Serial.print(mfrc522.uid.uidByte[i] < 0x10 ? " 0" : " ");
    Serial.print(mfrc522.uid.uidByte[i], HEX);
  }
  Serial.println();
  
  // 2.1 Authenticate if password provided
  if (useAuth) {
      if (!authenticateTag()) {
          // Auth failed, abort operation
          mfrc522.PICC_HaltA();
          mfrc522.PCD_StopCrypto1();
          cardActive = false;
          return;
      }
  }

  // 3. Action based on Mode
  if (writeMode) {
    writeTagContent();
  } else if (protectMode) {
    configureTagProtection();
  } else if (unprotectMode) {
    removeTagProtection();
  } else {
    readTagContent();
  }

  // 4. Visual/Audio Feedback (End)
  delay(100);
  digitalWrite(LED_PIN, LOW);

  // 5. Halt PICC logic
  if (queueCount > 0) {
      // If queue has more items, keep card active for next command
      // Skip Halt
      // cardActive remains true
  } else {
      mfrc522.PICC_HaltA();
      mfrc522.PCD_StopCrypto1();
      cardActive = false;
  }
}

/**
 * Print Help Message
 */
void printHelp() {
  Serial.println(F("--- Available Commands ---"));
  Serial.println(F("  read                -> Switch to Read Mode (Default)"));
  Serial.println(F("  clean [loop]              -> Erase Tag (Write Empty NDEF)"));
  Serial.println(F("  text <content> [loop]     -> Write Text Record (en)"));
  Serial.println(F("  uri <http://...> [loop]   -> Write URI Record"));
  Serial.println(F("  aar <pkg.name> [loop]     -> Write Android App Record"));
  Serial.println(F("  mime <type> <data> [loop] -> Write MIME Record"));
  Serial.println(F("  protect <pwd> [rw]  -> Set Password (4 hex bytes) & Protection"));
  Serial.println(F("  unprotect [pwd]     -> Remove Protection (Unlock Tag)"));
  Serial.println(F("  auth <pwd>          -> Set Password for next operations"));
  Serial.println(F("  cancel              -> Cancel current write operation (Reset to Read Mode)"));
  Serial.println(F("  CMD1 | CMD2 ...     -> Execute continuous commands (e.g. auth 123 | text hello)"));
  Serial.println(F("  help                -> Show this help message"));
  Serial.println(F("--------------------------"));
}

/**
 * Handle Serial Commands
 */
void handleSerialCommand() {
    String rawInput = Serial.readStringUntil('\n');
    rawInput.trim();
    if (rawInput.length() == 0) return;

    int startIndex = 0;
    int pipeIndex = rawInput.indexOf('|');
    
    while (pipeIndex != -1) {
        String cmdStr = rawInput.substring(startIndex, pipeIndex);
        cmdStr.trim();
        if (cmdStr.length() > 0) {
            parseAndEnqueue(cmdStr);
        }
        startIndex = pipeIndex + 1;
        pipeIndex = rawInput.indexOf('|', startIndex);
    }
    
    String lastCmd = rawInput.substring(startIndex);
    lastCmd.trim();
    if (lastCmd.length() > 0) {
        parseAndEnqueue(lastCmd);
    }
}

void parseAndEnqueue(String input) {
    input.trim();
    if (input.length() == 0) return;
    
    bool loop = false;
    if (input.endsWith(" loop")) {
        loop = true;
        input = input.substring(0, input.length() - 5);
        input.trim();
    }
    
    int spaceIndex = input.indexOf(' ');
    String cmd = (spaceIndex == -1) ? input : input.substring(0, spaceIndex);
    String arg = (spaceIndex == -1) ? "" : input.substring(spaceIndex + 1);
    
    cmd.toLowerCase();

    if (cmd == "read" || cmd == "cancel") {
        clearQueue();
        executeCommand(cmd, arg, loop);
        return;
    }
    
    if (cmd == "help") {
        executeCommand(cmd, arg, loop);
        return;
    }

    enqueue(cmd, arg, loop);
}

void executeCommand(String cmd, String arg, bool loopVal) {
    loopMode = loopVal;

    if (cmd == "help") {
        printHelp();
        return;
    }
    
    if (cmd == "read" || cmd == "cancel") {
        writeMode = false;
        protectMode = false;
        unprotectMode = false;
        useAuth = false; 
        loopMode = false;
        Serial.println(F("[MODE] Switched to READ Mode (Operation Cancelled/Reset)"));
        return;
    }
    
    if (cmd == "auth") {
        if (arg.length() < 8) {
             Serial.println(F("[ERR] Password must be 4 bytes Hex (8 chars). E.g., AABBCCDD"));
             return;
        }
        
        // Parse Password
        String pwdHex = arg.substring(0, 8);
        for (int i=0; i<4; i++) {
             String byteStr = pwdHex.substring(i*2, i*2+2);
             currentAuthPwd[i] = (byte) strtol(byteStr.c_str(), NULL, 16);
        }
        useAuth = true;
        Serial.print(F("[AUTH] Password set for next operations: "));
        Serial.println(pwdHex);
        return;
    }
    
    if (cmd == "unprotect") {
        if (arg.length() >= 8) {
             // Parse Password
             String pwdHex = arg.substring(0, 8);
             for (int i=0; i<4; i++) {
                  String byteStr = pwdHex.substring(i*2, i*2+2);
                  currentAuthPwd[i] = (byte) strtol(byteStr.c_str(), NULL, 16);
             }
             useAuth = true;
             Serial.print(F("[AUTH] Password set for unprotect: "));
             Serial.println(pwdHex);
        }
        
        unprotectMode = true;
        protectMode = false;
        writeMode = false;
        Serial.println(F("[MODE] Ready to REMOVE PROTECTION. Please tap a tag..."));
        if (!useAuth) {
            Serial.println(F("(Note: If tag is protected, use 'unprotect <pwd>' or 'auth <pwd>' first)"));
        }
        return;
    }
    
    if (cmd == "protect") {
        if (arg.length() < 8) {
             Serial.println(F("[ERR] Password must be 4 bytes Hex (8 chars). E.g., AABBCCDD"));
             return;
        }
        
        // Parse Password (first 8 chars)
        String pwdHex = arg.substring(0, 8);
        for (int i=0; i<4; i++) {
             String byteStr = pwdHex.substring(i*2, i*2+2);
             newPassword[i] = (byte) strtol(byteStr.c_str(), NULL, 16);
        }
        
        // Parse Option (rw)
        enableWriteProtection = true; // Default: Write Only Protected
        if (arg.indexOf("rw") > 0) {
             enableWriteProtection = false; // Read & Write Protected
        }
        
        protectMode = true;
        writeMode = false;
        unprotectMode = false;
        
        Serial.print(F("[MODE] Ready to SET PASSWORD: "));
        for(int i=0; i<4; i++) { Serial.print(newPassword[i], HEX); Serial.print(" "); }
        Serial.print(F(" (Protection: "));
        Serial.print(enableWriteProtection ? F("Write Only") : F("Read & Write"));
        Serial.println(F(")"));
        if (!cardActive) {
            Serial.println(F("Please tap a tag... (WARNING: IRREVERSIBLE IF PWD LOST)"));
        }
        return;
    }
    
    if (cmd == "clean") {
        prepareEmptyNdef();
        writeMode = true;
        protectMode = false;
        unprotectMode = false;
        writeType = "Empty NDEF (Format)";
        Serial.println(F("[MODE] Ready to CLEAN/FORMAT tag. Please tap a tag..."));
        return;
    }
    
    if (cmd == "text") {
        if (arg.length() == 0) { Serial.println(F("[ERR] Missing text content")); return; }
        // Optimization: Prevent buffer overflow and NTAG213 capacity issues
        if (arg.length() > 100) { Serial.println(F("[ERROR] Text too long (Max 100 chars)")); return; }
        
        prepareTextNdef(arg);
        writeMode = true;
        protectMode = false;
        unprotectMode = false;
        writeType = "Text: " + arg;
        Serial.println(F("[MODE] Ready to write TEXT. Please tap a tag..."));
        return;
    }
    
    if (cmd == "uri") {
        if (arg.length() == 0) { Serial.println(F("[ERR] Missing URI")); return; }
        prepareUriNdef(arg);
        writeMode = true;
        protectMode = false;
        unprotectMode = false;
        writeType = "URI: " + arg;
        Serial.println(F("[MODE] Ready to write URI. Please tap a tag..."));
        return;
    }
    
    if (cmd == "aar") {
        if (arg.length() == 0) { Serial.println(F("[ERR] Missing package name")); return; }
        prepareAarNdef(arg);
        writeMode = true;
        protectMode = false;
        unprotectMode = false;
        writeType = "AAR: " + arg;
        Serial.println(F("[MODE] Ready to write AAR. Please tap a tag..."));
        return;
    }
    
    if (cmd == "mime") {
        int firstSpace = arg.indexOf(' ');
        if (firstSpace == -1) { Serial.println(F("[ERR] Usage: mime <type> <data>")); return; }
        String type = arg.substring(0, firstSpace);
        String data = arg.substring(firstSpace + 1);
        prepareMimeNdef(type, data);
        writeMode = true;
        protectMode = false;
        unprotectMode = false;
        writeType = "MIME: " + type;
        Serial.println(F("[MODE] Ready to write MIME. Please tap a tag..."));
        return;
    }
    
    Serial.println(F("[ERR] Unknown command."));
}

/**
 * Remove Tag Protection (Set AUTH0 to 0xFF)
 */
void removeTagProtection() {
    Serial.println(F("[UNPROTECT] Removing Security..."));

    // 1. Identify Tag Model & Config Pages
    // Read Page 3 (CC)
    byte buffer[18];
    byte size = sizeof(buffer);
    MFRC522::StatusCode status = mfrc522.MIFARE_Read(3, buffer, &size);
    if (status != MFRC522::STATUS_OK) {
        Serial.println(F("[ERR] Failed to read Page 3. (Did you authenticate?)")); return;
    }
    
    int confPage = -1; // Configuration Page (MIRROR, AUTH0)
    
    if (buffer[2] == 0x12) { // NTAG213
        confPage = 41;
    } else if (buffer[2] == 0x3E) { // NTAG215
        confPage = 130;
    } else if (buffer[2] == 0x6D) { // NTAG216
        confPage = 226;
    } else {
        Serial.println(F("[ERR] Unsupported Tag Model."));
        return;
    }
    
    // 2. Reset AUTH0 to 0xFF (Disabled)
    // We write: 00 00 00 FF
    // This effectively sets AUTH0 to Page 255 (beyond memory), disabling protection.
    byte confBytes[] = {0x00, 0x00, 0x00, 0xFF}; 
    Serial.print(F("Resetting AUTH0 at Page ")); Serial.println(confPage);
    status = mfrc522.MIFARE_Ultralight_Write(confPage, confBytes, 4);
    if (status != MFRC522::STATUS_OK) {
        Serial.print(F("[ERR] Failed to reset AUTH0: "));
        Serial.println(mfrc522.GetStatusCodeName(status));
        return;
    }
    
    // 3. Reset ACCESS byte (Optional but recommended)
    // Page confPage + 1 -> [00 00 00 00]
    byte accessPageBytes[] = {0x00, 0x00, 0x00, 0x00};
    Serial.print(F("Resetting ACCESS at Page ")); Serial.println(confPage + 1);
    status = mfrc522.MIFARE_Ultralight_Write(confPage + 1, accessPageBytes, 4);
    if (status != MFRC522::STATUS_OK) {
        Serial.print(F("[ERR] Failed to reset ACCESS: "));
        Serial.println(mfrc522.GetStatusCodeName(status));
        return;
    }
    
    Serial.println(F("[SUCCESS] Protection Removed! Tag is now Open."));
    unprotectMode = false;
    
    if (queueCount == 0) {
        Serial.println(F("[MODE] Switched back to READ Mode"));
    }
}

/**
 * Configure Tag Protection (NTAG213/215/216)
 */
void configureTagProtection() {
    Serial.println(F("[PROTECT] Configuring Security..."));

    // 1. Identify Tag Model & Config Pages
    // Read Page 3 (CC)
    byte buffer[18];
    byte size = sizeof(buffer);
    MFRC522::StatusCode status = mfrc522.MIFARE_Read(3, buffer, &size);
    if (status != MFRC522::STATUS_OK) {
        Serial.println(F("[ERR] Failed to read Page 3.")); return;
    }
    
    int pwdPage = -1;  // PWD Page
    int packPage = -1; // PACK Page (Password ACK)
    int confPage = -1; // Configuration Page (MIRROR, AUTH0)
    
    if (buffer[2] == 0x12) { // NTAG213
        pwdPage = 43;
        packPage = 44;
        confPage = 41;
    } else if (buffer[2] == 0x3E) { // NTAG215
        pwdPage = 133;
        packPage = 134;
        confPage = 130;
    } else if (buffer[2] == 0x6D) { // NTAG216
        pwdPage = 229;
        packPage = 230;
        confPage = 226;
    } else {
        Serial.println(F("[ERR] Unsupported Tag Model for Protection."));
        return;
    }
    
    // 2. Write Password (PWD)
    // PWD is 4 bytes.
    Serial.print(F("Writing PWD to Page ")); Serial.println(pwdPage);
    status = mfrc522.MIFARE_Ultralight_Write(pwdPage, newPassword, 4);
    if (status != MFRC522::STATUS_OK) {
        Serial.print(F("[ERR] Failed to write Password: "));
        Serial.println(mfrc522.GetStatusCodeName(status));
        return;
    }
    
    // 3. Write PACK (Password ACK) - Optional but recommended
    // We set PACK to 0x8080 (Arbitrary)
    byte packBytes[] = {0x80, 0x80, 0x00, 0x00};
    Serial.print(F("Writing PACK to Page ")); Serial.println(packPage);
    status = mfrc522.MIFARE_Ultralight_Write(packPage, packBytes, 4);
    if (status != MFRC522::STATUS_OK) {
        Serial.print(F("[ERR] Failed to write PACK: "));
        Serial.println(mfrc522.GetStatusCodeName(status));
        return;
    }
    
    // 4. Configure Protection (AUTH0 & ACCESS)
    // We need to read current config first to preserve other bits (like MIRROR) if possible?
    // Actually, writing 4 bytes overwrites the whole page.
    // NTAG213 Page 41: [MIRROR, RFUI, MIRROR_PAGE, AUTH0]
    // NTAG213 Page 42: [ACCESS, RFUI, RFUI, RFUI]
    // Wait, MIFARE_Ultralight_Write writes 1 page (4 bytes).
    
    // Step 4.1: Set AUTH0 (Start of protected area)
    // We want to protect from Page 4 (User Memory Start)
    // But usually we set it to 0x04.
    // WARNING: Page 41 might contain Mirror config. Default is 00 00 00 FF (AUTH0=FF means disabled).
    // We write: 00 00 00 04
    byte confBytes[] = {0x00, 0x00, 0x00, 0x04}; 
    Serial.print(F("Writing AUTH0 to Page ")); Serial.println(confPage);
    status = mfrc522.MIFARE_Ultralight_Write(confPage, confBytes, 4);
    if (status != MFRC522::STATUS_OK) {
        Serial.print(F("[ERR] Failed to write AUTH0: "));
        Serial.println(mfrc522.GetStatusCodeName(status));
        return;
    }
    
    // Step 4.2: Set ACCESS (Protection bits)
    // Page confPage + 1
    // Byte 0: ACCESS
    // Bit 7: PROT (0 = Write Only protected, 1 = Read & Write protected)
    // Bit 6: CFGLCK (0 = Config open, 1 = Config Locked - BE CAREFUL)
    // Bit 3: NFC_CNT_EN
    // Bit 0-2: NFC_CNT_PWD_PROT
    
    byte accessByte = 0x00;
    if (!enableWriteProtection) { // If we want Read & Write protection
        accessByte |= 0x80; // Set PROT bit to 1
    }
    // We do NOT set CFGLCK (Bit 6) to avoid bricking configuration access easily.
    
    byte accessPageBytes[] = {accessByte, 0x00, 0x00, 0x00};
    Serial.print(F("Writing ACCESS to Page ")); Serial.println(confPage + 1);
    status = mfrc522.MIFARE_Ultralight_Write(confPage + 1, accessPageBytes, 4);
    if (status != MFRC522::STATUS_OK) {
        Serial.print(F("[ERR] Failed to write ACCESS: "));
        Serial.println(mfrc522.GetStatusCodeName(status));
        return;
    }
    
    Serial.println(F("[SUCCESS] Tag Protected!"));
    protectMode = false;
    
    if (queueCount == 0) {
        Serial.println(F("[MODE] Switched back to READ Mode"));
    }
}

/**
 * Prepare Empty NDEF Message
 */
void prepareEmptyNdef() {
    // TLV: 0x03 0x00 (NDEF Message, Length 0) + 0xFE (Terminator)
    ndefBuffer[0] = 0x03;
    ndefBuffer[1] = 0x00;
    ndefBuffer[2] = 0xFE;
    ndefSize = 3;
}

/**
 * Prepare Text NDEF Message (en)
 */
void prepareTextNdef(String text) {
    int textLen = text.length();
    int payloadLen = 3 + textLen; // 1 byte status + 2 bytes 'en' + text
    int totalLen = 2 + 1 + 1 + 1 + payloadLen + 1; // TLV Header(2) + RecordHeader(1) + TypeLen(1) + PayloadLen(1) + Payload + Terminator(1)
    
    // NDEF Message TLV
    ndefBuffer[0] = 0x03;
    ndefBuffer[1] = totalLen - 3; // Length of NDEF Message (excluding TLV header and Terminator)
    
    // Record Header (MB=1, ME=1, CF=0, SR=1, IL=0, TNF=1) -> 0xD1
    ndefBuffer[2] = 0xD1;
    ndefBuffer[3] = 0x01; // Type Length (1 byte for 'T')
    ndefBuffer[4] = payloadLen; // Payload Length
    ndefBuffer[5] = 'T'; // Type
    
    // Payload
    ndefBuffer[6] = 0x02; // Status byte: UTF-8, en length 2
    ndefBuffer[7] = 'e';
    ndefBuffer[8] = 'n';
    text.getBytes(&ndefBuffer[9], textLen + 1);
    
    // Terminator
    ndefBuffer[9 + textLen] = 0xFE;
    
    ndefSize = 9 + textLen + 1;
}

/**
 * Prepare URI NDEF Message
 */
void prepareUriNdef(String uri) {
    // Determine prefix
    byte prefixCode = 0x00;
    String cleanUri = uri;
    if (uri.startsWith("http://www.")) { prefixCode = 0x01; cleanUri = uri.substring(11); }
    else if (uri.startsWith("https://www.")) { prefixCode = 0x02; cleanUri = uri.substring(12); }
    else if (uri.startsWith("http://")) { prefixCode = 0x03; cleanUri = uri.substring(7); }
    else if (uri.startsWith("https://")) { prefixCode = 0x04; cleanUri = uri.substring(8); }
    else if (uri.startsWith("tel:")) { prefixCode = 0x05; cleanUri = uri.substring(4); }
    else if (uri.startsWith("mailto:")) { prefixCode = 0x06; cleanUri = uri.substring(7); }
    
    int uriLen = cleanUri.length();
    int payloadLen = 1 + uriLen; // 1 byte prefix + uri
    
    // TLV Header (2) + Record Header (1) + TypeLen (1) + PayloadLen (1) + Type (1) + Payload + Terminator (1)
    // NDEF Message TLV
    ndefBuffer[0] = 0x03;
    ndefBuffer[1] = 1 + 1 + 1 + 1 + payloadLen; // Header + TypeLen + PayloadLen + Type + Payload
    
    // Record Header (MB=1, ME=1, SR=1, TNF=1) -> 0xD1
    ndefBuffer[2] = 0xD1;
    ndefBuffer[3] = 0x01; // Type Length ('U')
    ndefBuffer[4] = payloadLen;
    ndefBuffer[5] = 'U';
    
    // Payload
    ndefBuffer[6] = prefixCode;
    cleanUri.getBytes(&ndefBuffer[7], uriLen + 1);
    
    // Terminator
    ndefBuffer[7 + uriLen] = 0xFE;
    
    ndefSize = 7 + uriLen + 1;
}

/**
 * Prepare Android App Record (AAR)
 */
void prepareAarNdef(String pkg) {
    int pkgLen = pkg.length();
    String type = "android.com:pkg";
    int typeLen = type.length();
    int payloadLen = pkgLen;
    
    // NDEF Message TLV
    ndefBuffer[0] = 0x03;
    ndefBuffer[1] = 1 + 1 + 1 + typeLen + payloadLen; 
    
    // Record Header (MB=1, ME=1, SR=1, TNF=4 External) -> 0xD4
    ndefBuffer[2] = 0xD4;
    ndefBuffer[3] = typeLen;
    ndefBuffer[4] = payloadLen;
    
    // Type
    type.getBytes(&ndefBuffer[5], typeLen + 1);
    
    // Payload
    pkg.getBytes(&ndefBuffer[5 + typeLen], pkgLen + 1);
    
    // Terminator
    ndefBuffer[5 + typeLen + pkgLen] = 0xFE;
    
    ndefSize = 5 + typeLen + pkgLen + 1;
}

/**
 * Prepare MIME Record
 */
void prepareMimeNdef(String type, String data) {
    int typeLen = type.length();
    int dataLen = data.length();
    
    // NDEF Message TLV
    ndefBuffer[0] = 0x03;
    ndefBuffer[1] = 1 + 1 + 1 + typeLen + dataLen; 
    
    // Record Header (MB=1, ME=1, SR=1, TNF=2 MIME) -> 0xD2
    ndefBuffer[2] = 0xD2;
    ndefBuffer[3] = typeLen;
    ndefBuffer[4] = dataLen;
    
    // Type
    type.getBytes(&ndefBuffer[5], typeLen + 1);
    
    // Payload
    data.getBytes(&ndefBuffer[5 + typeLen], dataLen + 1);
    
    // Terminator
    ndefBuffer[5 + typeLen + dataLen] = 0xFE;
    
    ndefSize = 5 + typeLen + dataLen + 1;
}

/**
 * Write NDEF Buffer to Tag with Verification
 */
void writeTagContent() {
    Serial.print(F("[WRITE] Writing ")); Serial.print(writeType); Serial.println(F("..."));
    
    // Check Card Type (must be Ultralight/NTAG)
    MFRC522::PICC_Type piccType = mfrc522.PICC_GetType(mfrc522.uid.sak);
    if (piccType != MFRC522::PICC_TYPE_MIFARE_UL) {
        Serial.println(F("[ERROR] Not an NTAG/Ultralight card. Cannot write NDEF."));
        if (loopMode) {
             Serial.println(F("[LOOP] Waiting for NTAG card..."));
        } else {
             writeMode = false;
             Serial.println(F("[MODE] Switched back to READ Mode"));
        }
        return;
    }
    
    // Check capacity (Page 3 CC)
    // Simple check: NDEF size vs estimated capacity
    // NTAG213: 144 bytes. NDEF max ~140 bytes.
    if (ndefSize > 144) {
        Serial.print(F("[WARN] Data size (")); Serial.print(ndefSize);
        Serial.println(F(") might exceed NTAG213 capacity!"));
    }

    // Write Page by Page (4 bytes at a time)
    // Start at Page 4
    byte pageBuffer[4];
    int bytesWritten = 0;
    int currentPage = 4;
    bool writeSuccess = true;
    
    while (bytesWritten < ndefSize) {
        // Fill 4-byte buffer
        for (int i = 0; i < 4; i++) {
            if (bytesWritten + i < ndefSize) {
                pageBuffer[i] = ndefBuffer[bytesWritten + i];
            } else {
                pageBuffer[i] = 0x00; // Padding
            }
        }
        
        // Write Page
        MFRC522::StatusCode status = mfrc522.MIFARE_Ultralight_Write(currentPage, pageBuffer, 4);
        if (status != MFRC522::STATUS_OK) {
            Serial.print(F("[ERROR] Write failed at page ")); Serial.print(currentPage);
            Serial.print(F(": ")); Serial.println(mfrc522.GetStatusCodeName(status));
            writeSuccess = false;
            break;
        }
        
        bytesWritten += 4;
        currentPage++;
    }
    
    if (!writeSuccess) {
        if (loopMode) {
             Serial.println(F("[LOOP] Write failed. Retrying..."));
        } else {
             writeMode = false;
             Serial.println(F("[MODE] Switched back to READ Mode"));
        }
        return;
    }
    
    // Verify Logic
    Serial.println(F("[VERIFY] Verifying data..."));
    bool verifySuccess = true;
    byte readBuffer[18]; // MIFARE_Read returns 16 bytes + 2 CRC
    byte size = sizeof(readBuffer);
    int bytesVerified = 0;
    currentPage = 4; // Reset to start
    
    while (bytesVerified < ndefSize) {
        // Read 4 pages (16 bytes) starting from currentPage
        // Note: We only care about the first 4 bytes for this specific page verification
        MFRC522::StatusCode status = mfrc522.MIFARE_Read(currentPage, readBuffer, &size);
        if (status != MFRC522::STATUS_OK) {
            Serial.print(F("[ERROR] Read failed during verify at page ")); Serial.println(currentPage);
            verifySuccess = false;
            break;
        }
        
        // Compare 4 bytes
        for(int i=0; i<4; i++) {
            if (bytesVerified + i < ndefSize) {
                if (readBuffer[i] != ndefBuffer[bytesVerified + i]) {
                    Serial.print(F("[ERROR] Mismatch at byte ")); Serial.print(bytesVerified + i);
                    Serial.print(F(" (Page ")); Serial.print(currentPage); Serial.print(F(" Byte ")); Serial.print(i);
                    Serial.print(F("). Expected: 0x")); Serial.print(ndefBuffer[bytesVerified + i], HEX);
                    Serial.print(F(", Got: 0x")); Serial.println(readBuffer[i], HEX);
                    verifySuccess = false;
                    break;
                }
            }
        }
        if (!verifySuccess) break;
        
        bytesVerified += 4;
        currentPage++;
    }
    
    if (verifySuccess) {
        Serial.println(F("[SUCCESS] Write & Verify Complete!"));
        writeMode = false; // Switch back to read mode
        loopMode = false; // Disable loop mode on success
        
        // If there are pending items in the queue, we shouldn't switch back to READ mode
        // Let the next command in the queue take over.
        if (queueCount == 0) {
            Serial.println(F("[MODE] Switched back to READ Mode"));
        }
    } else {
        Serial.println(F("[ERROR] Verification Failed"));
        if (loopMode) {
             Serial.println(F("[LOOP] Verification failed. Retrying..."));
        } else {
             writeMode = false;
             if (queueCount == 0) {
                 Serial.println(F("[MODE] Switched back to READ Mode"));
             }
        }
    }
}

/**
 * Authenticate with NTAG213/215/216 Password (PWD_AUTH)
 */
bool authenticateTag() {
    // 1. Check Card Type first
    MFRC522::PICC_Type piccType = mfrc522.PICC_GetType(mfrc522.uid.sak);
    if (piccType != MFRC522::PICC_TYPE_MIFARE_UL) {
        Serial.print(F("[AUTH] Skipped. Not an NTAG/Ultralight card. Type: "));
        Serial.println(mfrc522.PICC_GetTypeName(piccType));
        return true;
    }

    Serial.println(F("[AUTH] Attempting Password Authentication..."));
    
    // Command: 0x1B (PWD_AUTH)
    // Send: [1B] [PWD0] [PWD1] [PWD2] [PWD3] [CRC1] [CRC2]
    // Total 7 bytes (5 data + 2 CRC)
    
    byte buffer[9]; 
    buffer[0] = 0x1B; // PWD_AUTH Command
    for(int i=0; i<4; i++) buffer[1+i] = currentAuthPwd[i];
    
    // Calculate CRC
    byte crc[2];
    MFRC522::StatusCode status = mfrc522.PCD_CalculateCRC(buffer, 5, crc);
    if (status != MFRC522::STATUS_OK) {
        Serial.print(F("[AUTH] CRC Calculation Failed: "));
        Serial.println(mfrc522.GetStatusCodeName(status));
        return false;
    }
    buffer[5] = crc[0];
    buffer[6] = crc[1];
    
    // Response buffer (PACK + CRC)
    byte response[9];
    byte responseSize = sizeof(response);
    
    // Transceive (Send 7 bytes)
    status = mfrc522.PCD_TransceiveData(
        buffer, 
        7, 
        response, 
        &responseSize,
        NULL, // Valid bits
        0     // RX Align
    );
    
    if (status == MFRC522::STATUS_OK) {
        Serial.print(F("[AUTH] Success! PACK: "));
        if (responseSize >= 2) {
            Serial.print(response[0] < 0x10 ? "0" : ""); Serial.print(response[0], HEX);
            Serial.print(response[1] < 0x10 ? "0" : ""); Serial.println(response[1], HEX);
        } else {
            Serial.println(F("(No PACK received)"));
        }
        return true;
    } else {
        Serial.print(F("[AUTH] Failed: "));
        Serial.println(mfrc522.GetStatusCodeName(status));
        return false;
    }
}

/**
 * Helper to read data from various card types
 * - Supports NTAG213/215/216 (Auto-detect size)
 * - Identifies Mifare Classic 1K/4K (No dump/NDEF parsing due to auth)
 */
void readTagContent() {
  // 1. Identify Card Type
  MFRC522::PICC_Type piccType = mfrc522.PICC_GetType(mfrc522.uid.sak);
  Serial.print(F("[INFO] PICC Type: "));
  Serial.print(mfrc522.PICC_GetTypeName(piccType));
  Serial.println();

  // Handle Mifare Classic (1K/4K)
  if (piccType == MFRC522::PICC_TYPE_MIFARE_1K || piccType == MFRC522::PICC_TYPE_MIFARE_4K) {
    Serial.println(F("[WARN] Mifare Classic detected. Content reading requires authentication (Key A/B)."));
    Serial.println(F("[WARN] Skipping dump/NDEF parse for this demo."));
    return;
  }

  // Handle Ultralight / NTAG
  if (piccType != MFRC522::PICC_TYPE_MIFARE_UL) {
    Serial.println(F("[WARN] Unsupported Card Type for NDEF reading."));
    return;
  }

  // 2. Detect NTAG Version via Capability Container (CC) in Page 3
  // Page 3: [Magic: E1] [Ver: 10] [Size: XX] [Read/Write: XX]
  byte buffer[18];
  byte size = sizeof(buffer);
  
  // Read Page 3
  MFRC522::StatusCode status = mfrc522.MIFARE_Read(3, buffer, &size);
  if (status != MFRC522::STATUS_OK) {
    Serial.print(F("[ERR] Failed to read Page 3 (CC): "));
    Serial.println(mfrc522.GetStatusCodeName(status));
    return;
  }

  int memSize = buffer[2] * 8; // CC Size byte * 8 = Total User Memory in bytes
  int maxPage = 0;
  int cfgPage = -1; // Configuration Page for AUTH0/ACCESS
  String ntagModel = "Unknown Ultralight";

  if (buffer[2] == 0x12) {
    ntagModel = "NTAG213";
    maxPage = 39;  // 144 bytes / 4 = 36 pages (04-39)
    cfgPage = 41;  // Page 41: [MIRROR, RFUI, MIRROR_PAGE, AUTH0]
  } else if (buffer[2] == 0x3E) {
    ntagModel = "NTAG215";
    maxPage = 133; // 496 bytes
    cfgPage = 130; // Page 130
  } else if (buffer[2] == 0x6D) {
    ntagModel = "NTAG216";
    maxPage = 221; // 872 bytes
    cfgPage = 226; // Page 226
  } else {
    // Fallback or older Ultralight
    maxPage = 15; // Ultralight standard 64 bytes
  }

  Serial.print(F("[INFO] Detected Model: ")); Serial.print(ntagModel);
  Serial.print(F(" (User Mem: ")); Serial.print(memSize); Serial.println(F(" bytes)"));
  
  // --- Check Security Status (Lock / Password) ---
  if (cfgPage > 0) {
      byte cfgBuffer[18];
      byte cfgSize = sizeof(cfgBuffer);
      // Read Configuration Page (AUTH0)
      MFRC522::StatusCode cfgStatus = mfrc522.MIFARE_Read(cfgPage, cfgBuffer, &cfgSize);
      if (cfgStatus == MFRC522::STATUS_OK) {
          byte auth0 = cfgBuffer[3]; // Byte 3 is AUTH0 (First page protected)
          
          // Read Next Page (ACCESS)
          // Page cfgPage+1: [ACCESS, RFUI, RFUI, RFUI]
          // But MIFARE_Read reads 4 pages, so cfgBuffer[4] is Byte 0 of next page
          byte access = cfgBuffer[4]; // Byte 0 of Page cfgPage+1
          
          bool isProt = (access >> 7) & 1; // Bit 7: PROT (0=Write, 1=Read/Write)
          
          Serial.print(F("[SEC] Security Status: "));
          if (auth0 == 0xFF) {
              Serial.println(F("Unprotected (Open)"));
          } else {
              Serial.print(F("Protected from Page ")); Serial.print(auth0);
              Serial.print(F(" ("));
              Serial.print(isProt ? F("Read & Write") : F("Write Only"));
              Serial.println(F(" Locked)"));
          }
      } else {
          Serial.println(F("[SEC] Failed to read configuration (Access Denied?)"));
      }
  }

  Serial.println(F("--- NTAG Content (Full Dump) ---"));
  
  // Buffer to hold NTAG User Memory
  // Note: NTAG215 (504B) and NTAG216 (888B) are too large for simple stack buffer on Nano (2KB RAM).
  // We will limit buffer to ~256 bytes for NDEF parsing Demo.
  // If data > 256 bytes, we only dump Hex but skip NDEF parsing of end part.
  
  #define MAX_BUFFER_SIZE 256
  byte ntagBuffer[MAX_BUFFER_SIZE]; 
  memset(ntagBuffer, 0, sizeof(ntagBuffer));
  int bufferIndex = 0;
  bool bufferFull = false;

  // 3. Read All Pages (Chunks of 4)
  for (byte page = 4; page <= maxPage; page += 4) { 
    // Prevent reading beyond limits if maxPage is not multiple of 4
    // MIFARE_Read always reads 4 pages (16 bytes).
    status = mfrc522.MIFARE_Read(page, buffer, &size);
    if (status != MFRC522::STATUS_OK) {
      Serial.print(F("Read failed at page ")); Serial.println(page);
      break;
    }

    // Dump Hex to Serial (Always dump everything, no limit)
    Serial.print(F("Page "));
    if (page < 10) Serial.print(F("0"));
    if (page < 100) Serial.print(F("0")); // 3 digits for NTAG215/216
    Serial.print(page);
    Serial.print(F(": "));

    for (int i = 0; i < 16; i++) {
       if (buffer[i] < 0x10) Serial.print(F("0"));
       Serial.print(buffer[i], HEX);
       Serial.print(F(" "));
       
       // Store in buffer if space permits
       if (bufferIndex < MAX_BUFFER_SIZE) {
         ntagBuffer[bufferIndex++] = buffer[i];
       } else {
         bufferFull = true;
       }
    }
    
    // ASCII Dump
    Serial.print(F(" | "));
    for (int i = 0; i < 16; i++) {
      if (isPrintable(buffer[i])) Serial.write(buffer[i]);
      else Serial.print(F("."));
    }
    Serial.println();
    
    // NTAG216 has many pages, reading all might be slow.
    // For demo, we continue.
  }
  
  if (bufferFull) {
     Serial.println(F("[WARN] Content exceeds 256 bytes. NDEF parsing truncated."));
  }

  // 4. NDEF Parsing Logic (Same as before)
  Serial.println(F("--- NDEF Analysis ---"));
  
  // Check for NDEF Message TLV (Type 0x03)
  int index = 0;
  
  // Skip Lock Control TLV (0x01)
  if (index < bufferIndex && ntagBuffer[index] == 0x01) {
    int lockLen = ntagBuffer[index + 1]; 
    index += 2 + lockLen; 
    Serial.print(F("[INFO] Skipped Lock Control TLV, new index: ")); Serial.println(index);
  }

  if (index >= bufferIndex) return;

  // Check for NDEF Message TLV (0x03)
  if (ntagBuffer[index] != 0x03) {
    Serial.println(F("[INFO] No NDEF Message TLV (0x03) found."));
    return;
  }

  int ndefLen = ntagBuffer[index + 1];
  if (ndefLen == 0xFF) {
     // Long NDEF (3 bytes length: FF LL HH)
     if (index + 3 < bufferIndex) {
        ndefLen = (ntagBuffer[index + 2] << 8) | ntagBuffer[index + 3]; // Big Endian? Usually standard says ... wait.
        // NDEF TLV Length format:
        // Short: 1 byte (00-FE)
        // Long: 3 bytes (FF LL HH) -> Length = (LL << 8) | HH ? No, (HH << 8) | LL usually.
        // Let's assume standard High-Low for now or check spec. 
        // NFC Forum Type 2 Tag TS:
        // If len byte is FF, then next 2 bytes are length (High Byte first).
        ndefLen = (ntagBuffer[index + 2] << 8) | ntagBuffer[index + 3];
        index += 2; // Skip FF and Len byte (Wait, FF is len byte).
        // Actually: [03] [FF] [LenHigh] [LenLow] [Value...]
        // So index points to 03. index+1 is FF. index+2 is High. index+3 is Low.
        // Payload starts at index+4.
        index += 2; // Adjust for extra length bytes
     } else {
        Serial.println(F("[WARN] Buffer too short for Long NDEF Header."));
        return;
     }
  }
  
  Serial.print(F("[INFO] NDEF Message Length: ")); Serial.println(ndefLen);
  
  // Point to first Record Header
  int recordIndex = index + 2; 
  if (recordIndex >= bufferIndex) return;

  byte header = ntagBuffer[recordIndex];
  
  bool isSR = (header >> 4) & 1;
  int tnf = header & 0x07;

  if (!isSR) {
    Serial.println(F("[INFO] Not a Short Record (SR=0). Long Records not fully supported in this simple parser."));
    return;
  }

  int typeLen = ntagBuffer[recordIndex + 1];
  int payloadLen = ntagBuffer[recordIndex + 2];
  
  int typeIndex = recordIndex + 3;
  int payloadIndex = recordIndex + 3 + typeLen;

  // Check bounds
  if (payloadIndex + payloadLen > bufferIndex) {
    Serial.println(F("[WARN] Payload exceeds buffer (truncated)."));
    return;
  }


  // Check Type
  char typeVal = ntagBuffer[typeIndex];
  
  Serial.print(F("[INFO] Record Type: "));
  
  // 1. Well-Known Records (TNF=0x01)
  if (tnf == 0x01) {
    if (typeVal == 'T') {
      Serial.println(F("Text Record (T)"));
      
      // Parse Text Payload
      byte statusByte = ntagBuffer[payloadIndex];
      int langCodeLen = statusByte & 0x3F;
      bool isUtf16 = (statusByte >> 7) & 1;
      
      Serial.print(F("[INFO] Encoding: ")); Serial.println(isUtf16 ? F("UTF-16") : F("UTF-8"));
      Serial.print(F("[INFO] Language: "));
      for (int i = 0; i < langCodeLen; i++) {
        Serial.write(ntagBuffer[payloadIndex + 1 + i]);
      }
      Serial.println();
      
      // Actual Text
      int textStart = payloadIndex + 1 + langCodeLen;
      int textLen = payloadLen - 1 - langCodeLen;
      
      Serial.print(F("[DATA] Content: "));
      for (int i = 0; i < textLen; i++) {
        Serial.write(ntagBuffer[textStart + i]); 
      }
      Serial.println();
      
    } else if (typeVal == 'U') {
      Serial.println(F("URI Record (U)"));
      
      // URI Payload: Identifier Code (1 byte) + URI Field
      byte idCode = ntagBuffer[payloadIndex];
      Serial.print(F("[DATA] URI: "));
      printUriPrefix(idCode); // Helper function
      
      // Rest of URI
      for (int i = 1; i < payloadLen; i++) {
         Serial.write(ntagBuffer[payloadIndex + i]);
      }
      Serial.println();
      
    } else {
      Serial.print(F("Well-Known Type: ")); Serial.write(typeVal); Serial.println();
    }
    
  } 
  // 2. MIME Media Records (TNF=0x02)
  else if (tnf == 0x02) {
    String mimeType = "";
    for(int i=0; i<typeLen; i++) mimeType += (char)ntagBuffer[typeIndex+i];
    
    Serial.print(F("MIME Media ("));
    Serial.print(mimeType);
    Serial.println(F(")"));
    
    // 2.1 Wi-Fi Simple Configuration (application/vnd.wfa.wsc)
    if (mimeType == "application/vnd.wfa.wsc") {
        Serial.println(F("[DATA] Wi-Fi Config Detected"));
        // WSC uses TLV format (Tag 2 bytes, Length 2 bytes, Value)
        // OOB Attribute (0x10)
        int p = payloadIndex;
        int end = payloadIndex + payloadLen;
        
        while (p < end - 4) { // At least 4 bytes for T+L
            uint16_t type = (ntagBuffer[p] << 8) | ntagBuffer[p+1];
            uint16_t len  = (ntagBuffer[p+2] << 8) | ntagBuffer[p+3];
            p += 4;
            
            if (p + len > end) break; // Safety check
            
            // Credential (0x100E) - contains SSID/Key inside
            if (type == 0x100E) {
                // Parse inside Credential
                int cp = p;
                int cEnd = p + len;
                while (cp < cEnd - 4) {
                    uint16_t cType = (ntagBuffer[cp] << 8) | ntagBuffer[cp+1];
                    uint16_t cLen  = (ntagBuffer[cp+2] << 8) | ntagBuffer[cp+3];
                    cp += 4;
                    
                    if (cp + cLen > cEnd) break;
                    
                    if (cType == 0x1045) { // SSID
                        Serial.print(F("  SSID: "));
                        for(int k=0; k<cLen; k++) Serial.write(ntagBuffer[cp+k]);
                        Serial.println();
                    } else if (cType == 0x1027) { // Network Key
                        Serial.print(F("  Password: "));
                        for(int k=0; k<cLen; k++) Serial.write(ntagBuffer[cp+k]);
                        Serial.println();
                    } else if (cType == 0x1003) { // Auth Type
                         // 0x0001: Open, 0x0002: WPA-PSK, 0x0020: WPA2-PSK
                         uint16_t auth = (ntagBuffer[cp] << 8) | ntagBuffer[cp+1];
                         Serial.print(F("  Auth: ")); Serial.print(auth, HEX); Serial.println();
                    }
                    cp += cLen;
                }
            } 
            // Also sometimes SSID/Key are top-level attributes in some writers
            else if (type == 0x1045) { // SSID
                 Serial.print(F("  SSID: "));
                 for(int k=0; k<len; k++) Serial.write(ntagBuffer[p+k]);
                 Serial.println();
            } else if (type == 0x1027) { // Network Key
                 Serial.print(F("  Password: "));
                 for(int k=0; k<len; k++) Serial.write(ntagBuffer[p+k]);
                 Serial.println();
            }
            
            p += len;
        }
    } 
    // 2.2 Bluetooth OOB (application/vnd.bluetooth.ep.oob)
    else if (mimeType == "application/vnd.bluetooth.ep.oob") {
         Serial.println(F("[DATA] Bluetooth Pairing Info"));
         // Simple MAC address extraction (usually at start or reversed)
         // Payload structure: len(2) + MAC(6) + ...
         if (payloadLen >= 8) {
            Serial.print(F("  MAC: "));
            for (int k=7; k>=2; k--) { // Little Endian MAC often
               if (ntagBuffer[payloadIndex+k] < 0x10) Serial.print("0");
               Serial.print(ntagBuffer[payloadIndex+k], HEX);
               if (k>2) Serial.print(":");
            }
            Serial.println();
         }
    }
    // 2.3 Other MIME
    else {
        Serial.print(F("[DATA] Raw Data: "));
        
        // Check if MIME type suggests text content (e.g. text/vcard, text/plain, text/html)
        // or if it's unknown, we try to print all bytes if they look somewhat like text.
        // The issue before was 'isPrintable' filtering out Extended ASCII / UTF-8 multibyte chars.
        
        bool isTextMime = mimeType.startsWith("text/");
        
        for (int i = 0; i < payloadLen; i++) {
            byte b = ntagBuffer[payloadIndex + i];
            
            if (isTextMime) {
                // For text/* types, assume UTF-8 and dump everything except control chars
                // Allow newlines (0x0A, 0x0D) and tabs (0x09)
                if (b == 0x0A || b == 0x0D || b == 0x09 || b >= 0x20) {
                     Serial.write(b);
                } else {
                     // Replace non-printable control chars with dot, to keep layout clean
                     Serial.print(F(".")); 
                }
            } else {
                // For binary/unknown MIME, stick to safer printable filter but maybe allow more?
                // Standard isPrintable() is usually 0x20-0x7E.
                if (isPrintable(b)) {
                    Serial.write(b);
                } else {
                    Serial.print(F("."));
                }
            }
        }
        Serial.println();
    }
  }
  // 3. External Records (TNF=0x04)
  else if (tnf == 0x04) {
    Serial.println(F("External / Android Application Record (AAR)"));
    Serial.print(F("[DATA] Package: "));
    for (int i = 0; i < payloadLen; i++) {
      Serial.write(ntagBuffer[payloadIndex + i]);
    }
    Serial.println();
  } 
  else {
    Serial.print(F("Unknown (TNF=")); Serial.print(tnf); 
    Serial.print(F(", Type=")); Serial.write(typeVal); Serial.println(F(")"));
  }
  
  Serial.println(F("-------------------"));
}

/**
 * Helper to decode URI Identifier Code (RFC 2046)
 */
void printUriPrefix(byte code) {
  switch(code) {
    case 0x00: break; // No prefix
    case 0x01: Serial.print(F("http://www.")); break;
    case 0x02: Serial.print(F("https://www.")); break;
    case 0x03: Serial.print(F("http://")); break;
    case 0x04: Serial.print(F("https://")); break;
    case 0x05: Serial.print(F("tel:")); break;
    case 0x06: Serial.print(F("mailto:")); break;
    case 0x07: Serial.print(F("ftp://anonymous:anonymous@")); break;
    case 0x08: Serial.print(F("ftp://ftp.")); break;
    case 0x09: Serial.print(F("ftps://")); break;
    case 0x0A: Serial.print(F("sftp://")); break;
    case 0x0B: Serial.print(F("smb://")); break;
    case 0x0C: Serial.print(F("nfs://")); break;
    case 0x0D: Serial.print(F("ftp://")); break;
    case 0x0E: Serial.print(F("dav://")); break;
    case 0x0F: Serial.print(F("news:")); break;
    case 0x10: Serial.print(F("telnet://")); break;
    case 0x11: Serial.print(F("imap:")); break;
    case 0x12: Serial.print(F("rtsp://")); break;
    case 0x13: Serial.print(F("urn:")); break;
    case 0x14: Serial.print(F("pop:")); break;
    case 0x15: Serial.print(F("sip:")); break;
    case 0x16: Serial.print(F("sips:")); break;
    case 0x17: Serial.print(F("tftp:")); break;
    case 0x18: Serial.print(F("btspp://")); break;
    case 0x19: Serial.print(F("btl2cap://")); break;
    case 0x1A: Serial.print(F("btgoep://")); break;
    case 0x1B: Serial.print(F("tcpobex://")); break;
    case 0x1C: Serial.print(F("irdaobex://")); break;
    case 0x1D: Serial.print(F("file://")); break;
    case 0x1E: Serial.print(F("urn:epc:id:")); break;
    case 0x1F: Serial.print(F("urn:epc:tag:")); break;
    case 0x20: Serial.print(F("urn:epc:pat:")); break;
    case 0x21: Serial.print(F("urn:epc:raw:")); break;
    case 0x22: Serial.print(F("urn:epc:")); break;
    case 0x23: Serial.print(F("urn:nfc:")); break;
    default: Serial.print(F("(unknown prefix)")); break;
  }
}
