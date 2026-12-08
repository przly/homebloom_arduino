# Homebloom Arduino

Homebloom lets you control two moving flowers from a browser. Each flower has a distance sensor that can detect a hand and a small motor (a servo) that moves the petals. Start with the simulator to try the controls on your computer. When you have the physical flowers, use the same dashboard to test them.

## 1. Open the dashboard without hardware

1. Install the **LTS** version of [Node.js](https://nodejs.org/). It includes npm, the tool that starts the dashboard. This project needs Node.js 20 or newer.
2. On this repository's GitHub page, click **Code → Download ZIP**. Unzip the download. Open the folder that contains `package.json`.
3. Open a terminal in that folder. On a Mac, open **Terminal**, type `cd ` (include the space), drag the folder from Finder into Terminal, then press Return. On Windows, open the folder in File Explorer, right-click an empty area and choose **Open in Terminal**.
4. Type the following commands one line at a time. Press Return after each and wait for the first to finish. The first downloads the project's tools. The second starts the simulator.

   ```sh
   npm ci
   npm run simulate
   ```

5. Open [the dashboard on your computer](http://localhost:8000). Under **Servo controls**, select **Manual** and drag the slider. The opening percentage should change. The simulator also supplies changing distance readings so you can explore the graphs.
6. Keep the terminal open while you use the dashboard. To stop it, click the terminal and press **Ctrl+C**. Do this before switching to the physical flowers.

## 2. Connect the physical flowers

For an assembled installation, skip the wiring table and go straight to uploading the sketch. For a new build, gather an Arduino Uno, a USB **data** cable, jumper wires, an HC-SR04 distance sensor and a servo for each flower, and a regulated servo power supply rated for your motors. A compatible RGB NeoPixel is optional.

Disconnect power while wiring. The numbers below are printed beside the Uno's digital pins. **Trig** and **Echo** are printed on the sensor. The servo's signal wire is usually orange, yellow or white. Check the markings for your model.

| Wire | Flower 1 pin | Flower 2 pin |
| --- | --- | --- |
| Sensor Trig | D7 | D4 |
| Sensor Echo | D8 | D5 |
| Servo signal | D9 | D6 |

Connect each HC-SR04's **VCC** to Uno **5V** and **GND** to Uno **GND**. Connect servo power and ground to the servo supply, and join the supply ground to Uno **GND** so the motor can read the signal. If using a NeoPixel, its data input (**DIN**) goes to **D3**. Follow the pixel's power and ground markings. The sketch drives one pixel per board.

You can wire both flowers to one Uno using both columns. If each flower has its own Uno, use the Flower 1 column on the first board and the Flower 2 column on the second.

## 3. Upload the flower program

1. Install and open the [Arduino IDE](https://www.arduino.cc/en/software/). Connect the Uno to the computer by USB.
2. Open **GardenFlowers → GardenFlowers.ino** from the unzipped project folder. This is the program the Uno will run.
3. In the board selector, choose **Arduino Uno** and its USB port. If you have several ports listed, unplug and reconnect the board to see which entry reappears. Note its name if you have two boards. Install **Arduino AVR Boards** if prompted.
4. In the IDE's **Library Manager**, search for and install **Adafruit NeoPixel** and **Servo**. The sketch uses both libraries, even when you leave the light disconnected.
5. Click **Upload** (the right arrow) and wait for **Done uploading**. If using two boards, repeat for the other Uno with the same sketch. Close the IDE's **Serial Monitor** and **Serial Plotter** so the dashboard can use the USB connection.

## 4. Try a real movement

1. Power the servos and leave the Uno connected by USB. In the project terminal, run `npm start` for one board. For two boards, enter both port names in flower order after `npm start --`. For example, on Windows that might be `npm start -- COM3 COM4`. On a Mac it might be `npm start -- /dev/cu.usbmodem1101 /dev/cu.usbmodem1201`. Substitute the names you saw in the IDE.
2. Open [the dashboard](http://localhost:8000). Under **Arduino connections**, look for **Connected**. Select **Manual** and move the slider a little. Watch the petals as you adjust **Maximum opening (°)** to suit the mechanism.
3. Move your hand slowly toward one sensor. Its **Distance sensor** reading should decrease. Select **Proximity** to try sensor-driven movement. The graphs show each sensor alongside the other flower's opening so you can follow the interaction.

For a phone browser, connect to the same Wi-Fi and open the address printed beside **Phone on the same Wi-Fi** in the terminal. If you already have **The Garden App**, choose **Scan QR code** in the app and scan the code under **Connect The Garden App** on the computer.

## If you get stuck

| What you see | What to try |
| --- | --- |
| The terminal cannot find npm | Finish installing Node.js, then open a fresh terminal in the project folder. |
| npm cannot find package.json | Open the unzipped folder that contains that file and repeat step 1's terminal instructions. |
| No Arduino found | Try a USB data cable, check the port in the IDE, then use its name explicitly, for example `npm start -- COM3`. |
| The USB port is busy | Close Serial Monitor and Serial Plotter. Stop any previous dashboard with Ctrl+C and run the start command again. |
| Port 8000 is already in use | Stop the simulator or dashboard in its original terminal with Ctrl+C before starting another copy. |
| The angle changes on screen but the petals stay still | Disconnect power, check the servo signal pin, the motor supply and the shared ground, then reconnect and try Manual again. |

For your next session, open a terminal in the same folder and run `npm run simulate` or `npm start`. The Uno remembers the uploaded sketch after you unplug it.
