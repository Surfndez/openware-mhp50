// Pre-analysis setup for MHP50 APP (CH32F208, Cortex-M3) loaded raw at 0x08010000.
// Args: sfr.csv sram.bin ui.bin
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.mem.*;
import ghidra.program.model.symbol.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.data.*;
import java.io.*;
import java.util.*;

public class MHP50Setup extends GhidraScript {
    MemoryBlock uninit(String name, long a, long len, boolean vol) throws Exception {
        Memory mem = currentProgram.getMemory();
        AddressSpace sp = currentProgram.getAddressFactory().getDefaultAddressSpace();
        if (mem.getBlock(sp.getAddress(a)) != null) return null;
        MemoryBlock b = mem.createUninitializedBlock(name, sp.getAddress(a), len, false);
        b.setRead(true); b.setWrite(true); b.setVolatile(vol); b.setExecute(false);
        return b;
    }
    public void run() throws Exception {
        String[] args = getScriptArgs();
        Memory mem = currentProgram.getMemory();
        AddressSpace sp = currentProgram.getAddressFactory().getDefaultAddressSpace();
        for (MemoryBlock mb : mem.getBlocks()) if (mb.getStart().getOffset() == 0x08010000L) { mb.setName("APP"); mb.setWrite(false); mb.setExecute(true); }
        if (mem.getBlock(sp.getAddress(0x20000000L)) == null) {
            MemoryBlock b = mem.createInitializedBlock("SRAM", sp.getAddress(0x20000000L), new FileInputStream(args[1]), 0x10000, monitor, false);
            b.setRead(true); b.setWrite(true); b.setExecute(false);
        }
        File ui = new File(args[2]);
        if (mem.getBlock(sp.getAddress(0x08054000L)) == null) {
            MemoryBlock b = mem.createInitializedBlock("UI", sp.getAddress(0x08054000L), new FileInputStream(ui), ui.length(), monitor, false);
            b.setRead(true); b.setWrite(false); b.setExecute(false);
        }
        MemoryBlock bl = uninit("BOOTLOADER", 0x08000000L, 0x10000, false); if (bl != null) bl.setExecute(true);
        long appEnd = 0;
        for (MemoryBlock mb : mem.getBlocks()) if (mb.getName().equals("APP")) appEnd = mb.getEnd().getOffset() + 1;
        uninit("FLASH_GAP", appEnd, 0x08054000L - appEnd, false);
        long uiEnd = 0x08054000L + ui.length();
        uninit("FLASH_TAIL", uiEnd, 0x08078000L - uiEnd, false);
        uninit("SYSFLASH", 0x1FFF8000L, 0x7000, false);
        uninit("VENDOR_OB", 0x1FFFF700L, 0x180, false);
        uninit("APB1", 0x40000000L, 0x8000, true);
        uninit("APB2", 0x40010000L, 0x10000, true);
        uninit("AHB", 0x40020000L, 0x10000, true);
        uninit("PERIPH_BB", 0x42000000L, 0x600000, true);
        uninit("SRAM_BB", 0x22000000L, 0x200000, true);
        uninit("USBFS", 0x50000000L, 0x60000, true);
        uninit("PPB_SCS", 0xE000E000L, 0x1000, true);
        uninit("DBGMCU", 0xE0042000L, 0x100, true);
        SymbolTable st = currentProgram.getSymbolTable();
        Listing lst = currentProgram.getListing();
        BufferedReader br = new BufferedReader(new FileReader(args[0]));
        String line; Set<Long> done = new HashSet<>();
        while ((line = br.readLine()) != null) {
            String[] f = line.split(",", 4);
            long a = Long.parseLong(f[0], 16);
            Address ad = sp.getAddress(a);
            if (mem.getBlock(ad) == null) continue;
            boolean primary = !done.contains(a);
            Symbol s = st.createLabel(ad, f[1], SourceType.USER_DEFINED);
            if (primary) { s.setPrimary(); done.add(a);
                int sz = Integer.parseInt(f[2]);
                DataType dt = sz == 1 ? ByteDataType.dataType : sz == 2 ? WordDataType.dataType : DWordDataType.dataType;
                try { lst.createData(ad, dt); } catch (Exception e) {}
            }
        }
        String[][] ppb = {{"E000E010","SYST_CSR"},{"E000E014","SYST_RVR"},{"E000E018","SYST_CVR"},{"E000E100","NVIC_ISER0"},{"E000E104","NVIC_ISER1"},{"E000E180","NVIC_ICER0"},{"E000E184","NVIC_ICER1"},{"E000E200","NVIC_ISPR0"},{"E000E280","NVIC_ICPR0"},{"E000E400","NVIC_IPR0"},{"E000ED04","SCB_ICSR"},{"E000ED08","SCB_VTOR"},{"E000ED0C","SCB_AIRCR"},{"E000ED10","SCB_SCR"},{"E000ED18","SCB_SHPR1"},{"E000ED1C","SCB_SHPR2"},{"E000ED20","SCB_SHPR3"},{"E000ED24","SCB_SHCSR"},{"E0042004","DBGMCU_CR"}};
        for (String[] p : ppb) st.createLabel(sp.getAddress(Long.parseLong(p[0],16)), p[1], SourceType.USER_DEFINED);
        String[] exc = {"_initial_sp","Reset_Handler","NMI_Handler","HardFault_Handler","MemManage_Handler","BusFault_Handler","UsageFault_Handler","r7","r8","r9","r10","SVC_Handler","DebugMon_Handler","r13","PendSV_Handler","SysTick_Handler"};
        String[] irq = {"WWDG","PVD","TAMPER","RTC","FLASH","RCC","EXTI0","EXTI1","EXTI2","EXTI3","EXTI4","DMA1_Channel1","DMA1_Channel2","DMA1_Channel3","DMA1_Channel4","DMA1_Channel5","DMA1_Channel6","DMA1_Channel7","ADC1_2","USB_HP_CAN1_TX","USB_LP_CAN1_RX0","CAN1_RX1","CAN1_SCE","EXTI9_5","TIM1_BRK","TIM1_UP","TIM1_TRG_COM","TIM1_CC","TIM2","TIM3","TIM4","I2C1_EV","I2C1_ER","I2C2_EV","I2C2_ER","SPI1","SPI2","USART1","USART2","USART3","EXTI15_10","RTCAlarm","USBWakeUp","USBFS","USBFSWakeUp","ETH","ETHWakeUp","BB","LLE","TIM5","UART4","DMA1_Channel8","OSC32KCal","OSCWakeUp"};
        Address vb = sp.getAddress(0x08010000L);
        Map<Long,String> seen = new HashMap<>();
        for (int i = 0; i < 70; i++) {
            Address va = vb.add(i*4);
            try { lst.createData(va, PointerDataType.dataType); } catch (Exception e) {}
            if (i == 0) continue;
            long v = mem.getInt(va) & 0xffffffffL;
            if (v == 0) continue;
            String nm = i < 16 ? exc[i] : (irq[i-16] + "_IRQHandler");
            long t = v & ~1L;
            if (seen.containsKey(t)) { if (i >= 16 && seen.get(t).endsWith("_IRQHandler")) seen.put(t, "Default_Handler"); continue; }
            seen.put(t, nm);
        }
        for (Map.Entry<Long,String> e : seen.entrySet()) {
            Address t = sp.getAddress(e.getKey());
            st.createLabel(t, e.getValue(), SourceType.USER_DEFINED).setPrimary();
            disassemble(t);
            if (getFunctionAt(t) == null) createFunction(t, e.getValue());
            println(String.format("vec %08x %s", e.getKey(), e.getValue()));
        }
        Address m = sp.getAddress(0x08010118L);
        disassemble(m); if (getFunctionAt(m) == null) createFunction(m, "__main");
    }
}
