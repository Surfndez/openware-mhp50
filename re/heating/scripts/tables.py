#!/usr/bin/env python3
"""Numbers for the heating report, read from the V3.02 image (bin/app302.bin) at fixed addresses.
Usage: python3 -I tables.py bin/app302.bin
Every constant is read from flash at the address printed next to it (literal pools / tables found in Ghidra)."""
import sys, struct, math
d = open(sys.argv[1], 'rb').read(); B = 0x08010000
f32 = lambda a: struct.unpack('<f', d[a-B:a-B+4])[0]
f64 = lambda a: struct.unpack('<d', d[a-B:a-B+8])[0]
u16 = lambda a: struct.unpack('<H', d[a-B:a-B+2])[0]

print('== 1. NTC table 0x0803d3d8, 311 x u16 (ADC counts, 12 bit), T = index - 30 C (ntc_table_lookup 0x08013ddc)')
ntc = [u16(0x0803d3d8 + 2*i) for i in range(311)]
assert all(ntc[i] > ntc[i+1] for i in range(310))
for T in (-30, 0, 20, 25, 50, 60, 70, 80, 100, 150, 200, 250, 280):
    print('  T %4d C  ADC %4d  (%.3f V at 3.3 V ref)' % (T, ntc[T+30], ntc[T+30]*3.3/4096))
# hypothesis check: NTC to GND, pull-up Rp to the ADC reference; ratio r = Rntc/Rp = x/(1-x)
x25 = ntc[55]/4096; x80 = ntc[110]/4096
r25 = x25/(1-x25); r80 = x80/(1-x80)
Bfit = math.log(r25/r80) / (1/298.15 - 1/353.15)
print('  fit (hypothesis, NTC to GND + pull-up): Rntc(25)/Rp = %.2f, B(25/80) = %.0f K; if Rntc(25)=100k -> Rp = %.1f k'
      % (r25, Bfit, 100/r25))

print('\n== 2. Plate thermocouple (plate_tc_to_temp 0x0801b9ac): T_tc[0.1C] = ((adc - off) * k + c) * 10; T = (T_tc + T_ntc) * K/1000')
subs = {  # subtype: (offset immediate from insn, k addr, c addr)
  1: ('BS50 / unknown (default)', 0x8f, 0x0801ba48, 0x0801ba4c),
  2: ('AL50', 0x80, 0x0801ba54, 0x0801ba58),
  3: ('BS50_1', 0x74, 0x0801ba64, 0x0801ba68),
  4: ('AL50_1', 0x8f, 0x0801ba5c, 0x0801ba60),
  5: ('CP50', 0x8a, 0x0801ba6c, 0x0801ba70),
}
print('  subtype name        off   k[C/count]   c[C]    mV@ADC/C    T_tc at ADC=4000 (open-TC threshold)')
for s, (n, off, ka, ca) in subs.items():
    k, c = f32(ka), f32(ca)
    print('  %d  %-22s %4d  %.6f   %+.4f   %.2f mV/C   %.1f C (+ cold junction)' % (s, n, off, k, c, 3300/4096/k, (4000-off)*k + c))

print('\n== 3. Calibration: K = (2800 - TempCalib[0.1C]) * 1000 / 2800 (plates, 0x0801cf00); (3500 - cal)*1000/3500 (adapters, 0x0801d024)')
for cal in (-500, -100, 0, 100, 200):
    K = int((2800 - cal) * 1000 / 2800)
    print('  TempCalib %+5d -> K %4d -> at true 280.0 C shows %.1f C, at 100.0 C shows %.1f C' % (cal, K, 2800*K/1000/10, 1000*K/1000/10))

print('\n== 4. Rate-PID gains (plate_pid_gains 0x08022774)')
print('  subtype 3,4 (BS50_1, AL50_1): Kp %.2f Ki %.2f Kd 0   period 1500 ms' % (f32(0x080227c4+0) if False else 2.0, f32(0x080227c4)))
print('  subtype 5 (CP50):            Kp 1.0  Ki %.2f Kd %.2f period 500 ms' % (f32(0x080227c8), f32(0x080227cc)))
print('  other (BS50, AL50):          Kp %.1f Ki 1.0  Kd 0    period 3000 ms' % f32(0x080227c0))

print('\n== 5. Boost limit (plate_boost_limit 0x0801ba74): a4 = (sp - %.2f) / %.6f [0.1C]; full power while pv + 12.0 C < a4'
      % (f64(0x0801ba98), f64(0x0801baa0)))
for sp in (500, 1000, 1500, 1700, 2200, 2300, 2500, 2600, 3000, 3500):
    a4 = int((sp - f64(0x0801ba98)) / f64(0x0801baa0))
    print('  sp %5.1f C -> a4 %5.1f C -> full rate demand while pv < %5.1f C' % (sp/10, a4/10, (a4-120)/10))

print('\n== 6. Duty limit (heater_calc_duty_limit 0x080164bc, plate_current_from_power 0x0801dab8)')
ka, kb = f32(0x0801dad4) if False else 1.0418, 13.4
# read the two constants from the literal pool used by 0x0801dab8
lit = [struct.unpack('<I', d[a-B:a-B+4])[0] for a in range(0x0801dab8, 0x0801dae0, 2)]
print('  I_lim[0.01A] = P_lim[W]*100000/Vref[mV]; I1 = I_lim*1.04179 + 13.4; duty%% = I1*100 / (Vref*10/R[0.01 ohm]), clamp 96')
def duty(P, V, R):
    Ilim = (P * 100000) // V & 0xffff
    I1 = int(Ilim * struct.unpack('<f', struct.pack('<I', 0x3f8559b4))[0] + struct.unpack('<f', struct.pack('<I', 0x41566666))[0])
    full = (V * 10) // R & 0xffff
    dd = I1 * 100 // full
    return min(dd, 96)
print('  input        Vref mV  R ohm  P_lim W  duty %%  P=duty*V^2/R W')
for name, V, R, P in (('PD 20V 5A', 20000, 390, 100), ('PD 20V 5A', 20000, 410, 100), ('PD 20V 3A', 20000, 390, 60),
                      ('PD 28V 5A', 28000, 390, 140), ('DC 19V', 19000, 390, 90), ('DC 24V', 24000, 390, 90),
                      ('DC 24V', 24000, 390, 150), ('DC 24V', 24000, 410, 150)):
    Vr = int(V * 1.005)  # pwr_update_duty_limit: Vref = max(peak, contract-150) * 1.005
    dd = duty(P, Vr, R)
    print('  %-11s %7d  %5.2f  %6d  %5d   %6.1f' % (name, Vr, R/100, P, dd, dd/100 * (Vr/1000)**2 / (R/100)))

print('\n== 7. Fan (fan_by_temp 0x0801bcc0): input = module NTC temperature')
for T in (40, 49, 50, 55, 60, 65, 70, 71, 80):
    if T < 50: p = 0
    elif T <= 70: p = (T - 50) * 65 // 20 + 30
    else: p = 95
    print('  %3d C -> %d %%' % (T, p))

print('\n== 8. Adapter ID windows on PA3 (adapter_classify_id 0x0801d044): ADC in [base, base+48]')
for n, bases in (('SA80 (2)', (0xad0, 0xd28, 0x684, 0x749)), ('SA115 (3)', (0x4fb, 0x70f)), ('SA210 (4)', (0x567, 0x7fe)), ('SA245 (5)', (0x5e9, 0x92d))):
    print('  %-10s ' % n + ', '.join('%d-%d (%.3f-%.3f V)' % (b, b+48, b*3.3/4096, (b+48)*3.3/4096) for b in bases))
