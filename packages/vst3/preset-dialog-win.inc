// Called on the host UI thread only. Use absolute paths selected by the user;
// OFN_NOCHANGEDIR prevents affecting the DAW's working directory.
void presetDialog(bool saving) {
    // A modal dialog pumps host messages. Keep the view alive, and don't apply
    // its result if the host detached the editor while the dialog was open.
    const IPtr<RackEditor> keepAlive(this);
    const HWND openedFrom = root;
    finishGesture();
    try {
        wchar_t path[32768]{};
        if (saving) std::wcscpy(path, L"Bro.Kodr Rack.vkpreset");
        OPENFILENAMEW dialog{};
        dialog.lStructSize = sizeof(dialog);
        dialog.hwndOwner = GetAncestor(root, GA_ROOT);
        dialog.lpstrFile = path;
        dialog.nMaxFile = static_cast<DWORD>(std::size(path));
        dialog.lpstrFilter = L"Bro.Kodr preset (*.vkpreset)\0*.vkpreset\0JSON (*.json)\0*.json\0\0";
        dialog.lpstrDefExt = L"vkpreset";
        dialog.Flags = OFN_EXPLORER | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR |
                       (saving ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
        if (!(saving ? GetSaveFileNameW(&dialog) : GetOpenFileNameW(&dialog))) {
            if (CommDlgExtendedError()) throw std::runtime_error("Couldn't open the Windows file dialog.");
            return;
        }
        if (root != openedFrom) return;
        const std::filesystem::path selected(path);
        if (saving) {
            const auto data = exportPreset(*controller, selected.stem().u8string());
            std::ofstream file(selected, std::ios::binary | std::ios::trunc);
            if (!file.write(data.data(), data.size()).flush()) throw std::runtime_error("Couldn't write the preset file.");
        } else {
            std::ifstream file(selected, std::ios::binary | std::ios::ate);
            const auto length = file.tellg();
            if (length <= 0 || length > static_cast<std::streamoff>(maxPresetBytes))
                throw std::runtime_error("Couldn't open the preset, or its size is outside the 1 byte to 1 MB limit.");
            std::string data(static_cast<size_t>(length), '\0');
            if (!file.seekg(0).read(data.data(), length)) throw std::runtime_error("Couldn't read the preset file.");
            if (auto error = importPreset(*controller, data); !error.empty()) throw std::runtime_error(error);
            refresh();
        }
    } catch (const std::exception& error) {
        if (root != openedFrom) return;
        wchar_t message[512]{};
        int n = MultiByteToWideChar(CP_UTF8, 0, error.what(), -1, message, static_cast<int>(std::size(message)));
        MessageBoxW(root, n ? message : L"Couldn't read or write this preset.", L"Bro.Kodr presets", MB_OK | MB_ICONWARNING);
    }
}
