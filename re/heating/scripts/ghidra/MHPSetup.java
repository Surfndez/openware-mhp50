// MHP50 pre-analysis setup: memory blocks (SRAM image, SFR, PPB, UI, bootloader), SFR labels, vector table.
// args: sfr.csv ram.bin ui.bin(optional, "-" to skip)
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.mem.*;
import ghidra.program.model.symbol.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.data.*;
import java.io.*;
import java.util.*;

public class MHPSetup extends GhidraScript {
    MemoryBlock mk(String name, long a, long size) throws Exception {
        Memory mem = currentProgram.getMemory();
        AddressSpace sp = currentProgram.getAddressFactory().getDefaultAddressSpace();
        if (mem.getBlock(sp.getAddress(a)) != null) return mem.getBlock(sp.getAddress(a));
        return mem.createUninitializedBlock(name, sp.getAddress(a), size, false);
    }
    public void run() throws Exception {
        String[] args = getScriptArgs();
        Memory mem = currentProgram.getMemory();
        AddressSpace sp = currentProgram.getAddressFactory().getDefaultAddressSpace();
        if (mem.getBlock(sp.getAddress(0x20000000L)) == null) {
            MemoryBlock b = mem.createInitializedBlock("SRAM", sp.getAddress(0x20000000L), new FileInputStream(args[1]), 0x10000, monitor, false);
            b.setRead(true); b.setWrite(true); b.setExecute(false);
        }
        if (args.length > 2 && !args[2].equals("-") && mem.getBlock(sp.getAddress(0x08054000L)) == null) {
            File f = new File(args[2]);
            MemoryBlock b = mem.createInitializedBlock("UI", sp.getAddress(0x08054000L), new FileInputStream(f), f.length(), monitor, false);
            b.setRead(true); b.setWrite(false); b.setExecute(false);
        }
        MemoryBlock b;
        b = mk("SFR", 0x40000000L, 0x30000); b.setRead(true); b.setWrite(true); b.setVolatile(true); b.setExecute(false);
        b = mk("USBOTG", 0x50000000L, 0x60000); b.setRead(true); b.setWrite(true); b.setVolatile(true);
        b = mk("PPB_SCS", 0xE000E000L, 0x1000); b.setRead(true); b.setWrite(true); b.setVolatile(true);
        b = mk("BOOT", 0x08000000L, 0x10000); b.setRead(true); b.setExecute(true);
        b = mk("SYSMEM", 0x1FFF0000L, 0x10000); b.setRead(true);
        for (MemoryBlock mb : mem.getBlocks()) { if (mb.isInitialized() && mb.getStart().getOffset()==0x08010000L) { mb.setWrite(false); mb.setName("FLASH_APP"); } }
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
                int sz = Integer.parseInt(f[2].trim());
                DataType dt = sz == 1 ? ByteDataType.dataType : sz == 2 ? WordDataType.dataType : DWordDataType.dataType;
                try { lst.createData(ad, dt); } catch (Exception e) {}
            }
        }
        String[][] ppb = {{"E000E010","SYST_CSR"},{"E000E014","SYST_RVR"},{"E000E018","SYST_CVR"},{"E000E100","NVIC_ISER0"},{"E000E104","NVIC_ISER1"},{"E000E180","NVIC_ICER0"},{"E000E184","NVIC_ICER1"},{"E000E200","NVIC_ISPR"},{"E000E280","NVIC_ICPR"},{"E000E400","NVIC_IPR0"},{"E000ED04","SCB_ICSR"},{"E000ED08","SCB_VTOR"},{"E000ED0C","SCB_AIRCR"},{"E000ED10","SCB_SCR"},{"E000ED18","SCB_SHPR1"},{"E000ED1C","SCB_SHPR2"},{"E000ED20","SCB_SHPR3"}};
        for (String[] p : ppb) st.createLabel(sp.getAddress(Long.parseLong(p[0],16)), p[1], SourceType.USER_DEFINED);
        String[] exc = {"_initial_sp","Reset_Handler","NMI_Handler","HardFault_Handler","MemManage_Handler","BusFault_Handler","UsageFault_Handler","r7","r8","r9","r10","SVC_Handler","DebugMon_Handler","r13","PendSV_Handler","SysTick_Handler"};
        String[] irq = {"WWDG","PVD","TAMPER","RTC","FLASH","RCC","EXTI0","EXTI1","EXTI2","EXTI3","EXTI4","DMA1_Channel1","DMA1_Channel2","DMA1_Channel3","DMA1_Channel4","DMA1_Channel5","DMA1_Channel6","DMA1_Channel7","ADC1_2","USB_HP_CAN1_TX","USB_LP_CAN1_RX0","CAN1_RX1","CAN1_SCE","EXTI9_5","TIM1_BRK","TIM1_UP","TIM1_TRG_COM","TIM1_CC","TIM2","TIM3","TIM4","I2C1_EV","I2C1_ER","I2C2_EV","I2C2_ER","SPI1","SPI2","USART1","USART2","USART3","EXTI15_10","RTCAlarm","USBWakeUp","USBHD","USBHDWakeUp","ETH","ETHWakeUp","BB","LLE","TIM5","UART4","DMA1_Channel8","OSC32KCal","OSCWakeUp"};
        Address vb = sp.getAddress(0x08010000L);
        long dflt = mem.getInt(vb.add(16*4)) & 0xfffffffeL;  // first IRQ vector = default handler
        for (int i = 0; i < 70; i++) {
            Address va = vb.add(i*4);
            try { lst.createData(va, PointerDataType.dataType); } catch (Exception e) {}
            if (i == 0) continue;
            long v = mem.getInt(va) & 0xffffffffL;
            if (v == 0) continue;
            String nm = i < 16 ? exc[i] : (irq[i-16] + "_IRQHandler");
            if (i >= 16 && (v & ~1L) == dflt) nm = "Default_Handler";
            Address t = sp.getAddress(v & ~1L);
            if (mem.getBlock(t) == null || !mem.getBlock(t).isInitialized()) continue;
            Symbol ex = st.getPrimarySymbol(t);
            if (ex != null && ex.getSource() == SourceType.USER_DEFINED) st.createLabel(t, nm, SourceType.USER_DEFINED);
            else st.createLabel(t, nm, SourceType.USER_DEFINED).setPrimary();
            disassemble(t);
            if (getFunctionAt(t) == null) createFunction(t, null);
            println(String.format("vec %d %s -> %08x", i, nm, v));
        }
        Address ep = sp.getAddress(0x08010118L);
        disassemble(ep); if (getFunctionAt(ep) == null) createFunction(ep, "__main");
    }
}
