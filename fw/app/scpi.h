/*
 * The plate's command channel: text commands in the shape of SCPI, the same over USB and over Bluetooth
 * (docs/SPEC.md 1), in the application and, over USB, in the loader. The phone app (docs/app/,
 * devices/mhp50/protocol.js mirrors this table) and tools/mhp50.py speak it; change them together. The parsing, the
 * error queue and the commands the loader has too are fw/common/scpi_core.c, the application's own commands scpi.c.
 *
 * Transports. Each is a pipe of bytes with its own input, output and error queue:
 *   USB        a serial port, CDC ACM (1209:0003; ttyACM on Linux, cu.usbmodem on macOS, a COM port on Windows): what
 *              the host writes is the input, the output comes back as it is made; the line coding and the control
 *              lines are taken and mean nothing. An input with no room for another packet leaves the host's packets
 *              waiting (NAK) until it has room, so nothing is lost and the host's write just takes longer; a reply
 *              that ends on a full 64-byte packet is followed by an empty one. A host that sets the configuration (a
 *              plug, a bus reset) empties the pipe. The application's port shares the device with its USB disk
 *   Bluetooth  the Nordic UART Service, 6e400001-b5a3-f393-e0a9-e50e24dcca9e: what the phone writes into
 *              6e400002-b5a3-f393-e0a9-e50e24dcca9e (write, write without response) is the input, the output goes out
 *              in notifications of 6e400003-b5a3-f393-e0a9-e50e24dcca9e, at most ATT MTU - 3 bytes each; a write the
 *              input has no room for takes none of its bytes and is answered with an ATT error, and the phone sends it
 *              again (a write without response gets no answer, so the phone writes with one); a disconnect empties
 *              the pipe; the plate advertises the service's UUID and, in the scan response, its name MHP50-XXXXXXXX
 *              (the first 4 bytes of the chip UID in hex)
 * The main loop executes the commands of both pipes: one of each pipe a pass, and none of a pipe while the answer of
 * its last one is still going into its output. So the answers come in the order of the commands, and the screen a
 * command changed (SYSTem:KEY, HEAT...) is built before the pipe's next command reads it with MEASure?.
 *
 * Syntax, a subset of SCPI-99 and IEEE 488.2, in the words the soldering station TS1C uses for the same things:
 *   - a line ends in LF, a CR before it is ignored; it carries one command or several separated by ';', each with its
 *     full header, each carried out once the ';' or the LF after it has come; a line without a block holds at most
 *     256 bytes. A line too long (-363), a block header that is not one (-160), anything but ';' or LF after a
 *     block (-102) or an error in the header of a command a block is given to (-113, -108, -109, -102) ends the line
 *     there: the rest of its commands are not carried out, its queries keep their places. A command that takes its
 *     block and refuses it (-200, -222, -224, -257...) does not end the line
 *   - the header is case-insensitive, in the short form (the capitals below) or the long one, the leading ':'
 *     optional; parameters follow one or more spaces, separated by ','
 *   - a number is decimal with an optional sign and fraction; a string is in double quotes, with no quote inside;
 *     a boolean is ON, OFF, 1 or 0; a block is #<d><length><bytes>, d the count of digits of length, 1 to 9
 *   - the answers of the queries of one line go out as one line ended by LF, separated by ';'; a block answer is
 *     #<d><length><bytes>; a query that fails answers nothing in its place, which stays (the ';' around it go out
 *     all the same, and a line whose queries all failed answers an empty line), and its error goes into the queue
 *   - an answer of several values is NAME=value pairs separated by ',', the names in capitals; a text value is in
 *     double quotes, a '"' inside it goes out as '\''; a boolean answers ON or OFF; a number that does not exist is
 *     9.91E37, as in SCPI
 *   - a command without '?' answers nothing: what it could not do goes into the error queue of its pipe (8
 *     entries; a full queue replaces its last entry with -350), which SYSTem:ERRor? reads oldest first
 *
 * Commands of both images (the loader has these and no others):
 *   *IDN?                      OpenWare,MHP50,<chip UID, 24 hex digits>,<build id of the image, 8 hex digits>; the
 *                              loader says MHP50-LOADER for MHP50
 *   SYSTem:ERRor?              <code>,"<text>", oldest first; 0,"No error" when the queue is empty
 *   SYSTem:INFO?               MODE (LOADER or APP), IMAGE_ID (the build id, 8 hex digits), RESET (what reset the chip
 *                              last: POWER, PIN, SOFTWARE, WATCHDOG, WINDOW_WATCHDOG, LOW_POWER, UNKNOWN), NAME=value
 *   SYSTem:RESet [LOAD]        reset the chip at once: the loader then starts the application, or with LOAD stays; what
 *                              the output has not sent yet is lost
 *   SYSTem:FAULt?              the fault record of the application (fw/app/fault.c), NAME=value: IMAGE_ID (8 hex
 *                              digits), IPSR, then SP, R0, R1, R2, R3, R12, LR, PC, XPSR as 8 hex digits each; an
 *                              empty answer when none is recorded. Not the error queue of SYSTem:ERRor?
 *   SYSTem:FAULt:CLEar         forget the fault record
 *   LOG?                       the log text written since this pipe's last LOG? (the first one since the pipe was
 *                              emptied: the whole ring from its oldest whole line), as a block of whole lines; what
 *                              the ring overwrote before it was read is gone. The loader reads the ring the
 *                              application left; it is empty while no application has set it up since power-on
 *   LOG:ALL?                   the whole log ring as a block; in both a byte the ring writes over while the block
 *                              goes out comes as a zero
 *   MEMory:READ? <address>,<length>
 *                              bytes of the chip's memory map from address as one block, read in pieces as the pipe
 *                              takes them: flash, the option bytes, the UID, RAM; an address nothing answers at faults
 *   FLASh:ERASe <address>      erase the 256-byte page at address (a multiple of 256): in the loader a page of the
 *                              application, 0x08012000-0x08052FFF, in the application one of the loader,
 *                              0x08010000-0x08011FFF
 *   FLASh:WRITe <address>,<block>
 *                              program 2 to 256 bytes, an even number of them, at an even address of the same range
 *                              into erased flash, then read them back and compare them
 *   Addresses and lengths are whole decimal numbers up to 4294967295 (0x08012000 is 134291456).
 *
 * Commands of the application:
 *   SYSTem:KEY A|B[,<ms>]      a press of the left or right button held for ms, 30 to 10000, 100 when left out; above
 *                              700 ms it is a long press, as the buttons count it; the press goes in at once, ms
 *                              only makes it short or long
 *   SYSTem:CRASh               fall over on purpose: an undefined instruction, so the fault handler writes its
 *                              record and resets into the loader. Answers nothing - the port goes away with the
 *                              chip and comes back as the loader, where SYSTem:FAULt? holds the record
 *   SYSTem:HANG                hang on purpose: interrupts off and a loop that never ends, so the watchdog resets
 *                              the chip in 8.9 to 16 seconds (11.8 s measured) and the loader stays in itself.
 *                              Answers nothing either; the heater is turned off before the interrupts go, because
 *                              the countdown that ends a burst lives in SysTick
 *   Neither of the two is in the phone application's map of headers (docs/app/): they are for a client that drives
 *   the plate on a bench, not for a hand holding a phone.
 *   MEASure?                   what the plate is doing, NAME=value in this order:
 *                                RUN           IDLE, HEAT (manual heating going), PROG (a program going), END (the
 *                                              screen that says how a run ended is open), DISK (the disk mode is open)
 *                                MODULE        NONE, BS50, AL50, BS50_1, AL50_1, CP50, PLATE (subtype unknown), SA80,
 *                                              SA115, SA210, SA245
 *                                TEMP          the plate, C with one decimal; 9.91E37 when no plate is in the
 *                                              socket (the glass shows dashes; an open thermocouple reads 500.0
 *                                              there and here)
 *                                SETPOINT      what the regulator drives now, C with one decimal; 9.91E37 when
 *                                              nothing heats (no run, the end screen, a K201 wait)
 *                                POWER         W the plate takes now, as the glass shows it; 0 when nothing heats
 *                                POWER_MAX     W the input can give, as the glass shows it
 *                                INPUT         NONE, DC (the jack), USB (USB-C without a PD contract), PD (USB-C
 *                                              with one)
 *                                VIN           mV of the input
 *                                FILE          "<the program file of the run going or of the one the end screen
 *                                              tells of, as MMEMory:CATalog? names it, cut at 64 bytes>"; "" otherwise
 *                                STEP          the step going, from 1, as the title's "4/5" counts; 0 outside PROG
 *                                STEPS         the steps of that program; 0 outside PROG
 *                                ELAPSED       s since the run going started, or the length of the run on END; 0
 *                                              otherwise
 *                                TITLE         "<the title of the screen now, as the screen line of the log has it>"
 *                                MSG           "<the message bar now, its left part>"
 *                                MSG_RIGHT     "<the message bar now, its right part>", "" when none
 *                                BLOCK         "<why HEAT ON would be refused now, in the screen's words: Put a plate
 *                                              on to start, USB power cannot heat..., or USB disk mode is on>"; ""
 *                                              when it would start
 *   TEMPerature <C>            the setpoint of manual heating, whole C from 50 to the module's limit: what HEAT ON
 *                              starts at, and the setpoint of the manual heating going moves to it
 *   TEMPerature?               that setpoint, whole C
 *   HEAT ON|OFF                ON: start manual heating at TEMPerature, nothing while it goes; OFF: stop the run
 *                              going, manual or a program, as the right hold does, and nothing when there is none. A
 *                              start leaves the screen a start by the buttons opens
 *   HEAT?                      ON while a run goes, manual or a program; OFF otherwise
 *   PROGram:RUN "<file>"       start the program in this file of the disk (the name as MMEMory:CATalog? gives it,
 *                              case-insensitive); the screen is the one a start by the buttons opens
 *   SETTings?                  every setting, NAME=value: BACKLIGHT (1..9), BEEP (ON|OFF), DC_POWER (36..150 W),
 *                              PD_POWER (0..140 W, 0 = the whole power of the contract), TIP_OFFSET (-20.0..20.0 C
 *                              in steps of 0.5, one decimal), TILT (ON|OFF), PRESET_1..PRESET_4 (50..350 C in steps
 *                              of 5)
 *   SETTings:<NAME> <value>    one of them, by its full name, in the same units; applied at once and stored, as the
 *                              settings screen does it
 *   SETTings:<NAME>?           its value
 *   PD?                        the USB-PD contract and the source's capabilities last received, NAME=value:
 *                              CONTRACT_MV and CONTRACT_MA (0 without a contract), PDO_COUNT, then PDO1..PDOn, each
 *                              the raw object as 0x and 8 hex digits (0x0001912C), as the soldering iron writes it
 *   MMEMory:CATalog?           <used bytes>,<free bytes>[,"<name>,,<size>"...]: the files of the root directory
 *   MMEMory:DATA? "<name>"     the whole file as one block, whatever its length (RUNLOG.TXT is up to 512 KiB): read
 *                              in pieces as the pipe takes them, never held whole
 *   MMEMory:DATA "<name>",<block>
 *                              write the file into the root directory, replacing one of that name: 1..64 bytes of
 *                              name, at most 4096 bytes; on the disk before the pipe's next command is taken
 *   MMEMory:DELete "<name>"    delete the file
 *   MMEMory:INITialize         rewrite the volume into the empty stock one, losing every file on it
 *   SPI:READ? <address>,<length>
 *                              bytes of the W25Q64 from address as one block, inside its 8 MiB, read in pieces as the
 *                              pipe takes them
 *
 * Errors, with the texts that go out:
 *   -100 "Command error"        -102 "Syntax error"           -108 "Parameter not allowed"
 *   -109 "Missing parameter"    -113 "Undefined header"       -160 "Block data error"
 *   -222 "Data out of range"    -224 "Illegal parameter value"
 *   -221 "<the screen's words>" a start the plate refuses, with the words its own screen gives for it: "Put a plate
 *                               on to start", "Bad program, line 5", "Line 2 asks too much heat", "No plate
 *                               contact", "Tilt sensor is dead"...
 *   -200 "A run is going"       a start, a write of the disk or a setting the plate's own screens refuse during a run
 *   -200 "USB disk mode is on"  any command on the volume, or a start, while the computer owns it
 *   -250 "Mass storage error"   the volume did not mount, or FatFs failed a read or a write
 *   -256 "File name not found"  -257 "File name error"
 *   -311 "Memory error"         FLASh:ERASe or FLASh:WRITe failed, or the flash did not read back what it should
 *   -350 "Queue overflow"       -363 "Input buffer overrun"
 */

#ifndef SCPI_H
#define SCPI_H

#include "scpi_core.h"

#endif
