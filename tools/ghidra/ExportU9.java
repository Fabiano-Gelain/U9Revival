// Exports functions, call edges, strings and imports of the current program as TSV files.
// Usage (headless): -postScript ExportU9.java <outDir>
// @category U9 Revival

import java.io.File;
import java.io.PrintWriter;
import java.util.Set;
import java.util.TreeSet;

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Data;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.FunctionManager;
import ghidra.program.model.symbol.Reference;
import ghidra.program.model.symbol.ReferenceManager;
import ghidra.program.util.DefinedStringIterator;

public class ExportU9 extends GhidraScript {

    private static final int MAX_XREFS = 32;

    private FunctionManager fm;
    private ReferenceManager rm;

    @Override
    protected void run() throws Exception {
        String[] args = getScriptArgs();
        File out = new File(args.length > 0 ? args[0] : "re/exports");
        out.mkdirs();
        fm = currentProgram.getFunctionManager();
        rm = currentProgram.getReferenceManager();

        exportFunctions(new File(out, "functions.tsv"), new File(out, "calls.tsv"));
        exportStrings(new File(out, "strings.tsv"));
        exportImports(new File(out, "imports.tsv"));
    }

    private void exportFunctions(File funcFile, File callFile) throws Exception {
        try (PrintWriter fw = new PrintWriter(funcFile, "UTF-8");
             PrintWriter cw = new PrintWriter(callFile, "UTF-8")) {
            fw.println("address\tname\tsize\tcallers\tcallees\tsignature");
            cw.println("caller\tcallee");
            for (Function f : fm.getFunctions(true)) {
                monitor.checkCancelled();
                Set<Function> callers = f.getCallingFunctions(monitor);
                Set<Function> callees = f.getCalledFunctions(monitor);
                fw.printf("%s\t%s\t%d\t%d\t%d\t%s%n", f.getEntryPoint(), f.getName(),
                        f.getBody().getNumAddresses(), callers.size(), callees.size(),
                        clean(f.getSignature().getPrototypeString()));
                for (Function c : callees) {
                    cw.printf("%s\t%s%n", f.getEntryPoint(), c.isExternal() ? c.getName() : c.getEntryPoint());
                }
            }
        }
    }

    private void exportStrings(File file) throws Exception {
        try (PrintWriter w = new PrintWriter(file, "UTF-8")) {
            w.println("address\tvalue\treferencing_functions");
            for (Data d : DefinedStringIterator.forProgram(currentProgram)) {
                monitor.checkCancelled();
                Object v = d.getValue();
                if (v == null) {
                    continue;
                }
                w.printf("%s\t%s\t%s%n", d.getAddress(), clean(v.toString()),
                        String.join(",", referencingFunctions(d.getAddress())));
            }
        }
    }

    // PE imports are reached through IAT slots: code -> IAT pointer -> external symbol.
    private void exportImports(File file) throws Exception {
        try (PrintWriter w = new PrintWriter(file, "UTF-8")) {
            w.println("library\tname\treferencing_functions");
            for (Function ext : fm.getExternalFunctions()) {
                monitor.checkCancelled();
                Set<String> users = new TreeSet<>();
                for (Reference r : rm.getReferencesTo(ext.getEntryPoint())) {
                    users.addAll(referencingFunctions(r.getFromAddress()));
                }
                String lib = ext.getExternalLocation() != null
                        ? ext.getExternalLocation().getLibraryName() : "";
                w.printf("%s\t%s\t%s%n", lib, ext.getName(), String.join(",", users));
            }
        }
    }

    private Set<String> referencingFunctions(Address target) {
        Set<String> result = new TreeSet<>();
        for (Reference r : rm.getReferencesTo(target)) {
            Function f = fm.getFunctionContaining(r.getFromAddress());
            if (f != null) {
                result.add(f.getEntryPoint().toString());
            }
            if (result.size() >= MAX_XREFS) {
                break;
            }
        }
        return result;
    }

    private static String clean(String s) {
        return s.replace("\\", "\\\\").replace("\t", "\\t").replace("\r", "\\r").replace("\n", "\\n");
    }
}
