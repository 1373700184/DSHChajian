#include <windows.h>
#include <uiautomation.h>

#include <algorithm>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <iterator>
#include <unordered_map>
#include <vector>

namespace {

template <typename T> void release(T*& pointer) { if (pointer) { pointer->Release(); pointer = nullptr; } }

std::string utf8(const std::wstring& value) {
  if (value.empty()) return {};
  const int length = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
  std::string result(length, '\0');
  WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), result.data(), length, nullptr, nullptr);
  return result;
}

std::wstring wide(const std::string& value) {
  if (value.empty()) return {};
  const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0);
  if (!length) throw std::runtime_error("Invalid UTF-8 input.");
  std::wstring result(length, L'\0');
  MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), result.data(), length);
  return result;
}

std::string escapeJson(const std::string& value) {
  std::string output;
  output.reserve(value.size() + 8);
  for (unsigned char character : value) {
    switch (character) {
      case '"': output += "\\\""; break;
      case '\\': output += "\\\\"; break;
      case '\b': output += "\\b"; break;
      case '\f': output += "\\f"; break;
      case '\n': output += "\\n"; break;
      case '\r': output += "\\r"; break;
      case '\t': output += "\\t"; break;
      default:
        if (character < 0x20) { char buffer[7]; sprintf_s(buffer, "\\u%04x", character); output += buffer; }
        else output += static_cast<char>(character);
    }
  }
  return output;
}

std::optional<std::string> jsonString(const std::string& json, const char* key) {
  const std::string marker = std::string("\"") + key + "\"";
  size_t position = json.find(marker);
  if (position == std::string::npos || (position = json.find(':', position + marker.size())) == std::string::npos) return std::nullopt;
  position = json.find_first_not_of(" \t\r\n", position + 1);
  if (position == std::string::npos || json[position] != '"') return std::nullopt;
  std::string result;
  for (++position; position < json.size(); ++position) {
    const char character = json[position];
    if (character == '"') return result;
    if (character != '\\') { result += character; continue; }
    if (++position == json.size()) break;
    switch (json[position]) {
      case '"': result += '"'; break; case '\\': result += '\\'; break; case '/': result += '/'; break;
      case 'b': result += '\b'; break; case 'f': result += '\f'; break; case 'n': result += '\n'; break;
      case 'r': result += '\r'; break; case 't': result += '\t'; break;
      default: throw std::runtime_error("Unsupported JSON escape sequence.");
    }
  }
  throw std::runtime_error("Unterminated JSON string.");
}

std::optional<int> jsonInt(const std::string& json, const char* key) {
  const std::string marker = std::string("\"") + key + "\"";
  size_t position = json.find(marker);
  if (position == std::string::npos || (position = json.find(':', position + marker.size())) == std::string::npos) return std::nullopt;
  position = json.find_first_not_of(" \t\r\n", position + 1);
  if (position == std::string::npos) return std::nullopt;
  try { return std::stoi(json.substr(position)); } catch (...) { return std::nullopt; }
}

void check(HRESULT result, const char* operation) {
  if (FAILED(result)) { char message[128]; sprintf_s(message, "%s failed (HRESULT 0x%08lx).", operation, static_cast<unsigned long>(result)); throw std::runtime_error(message); }
}

class Service {
 public:
  Service() { check(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&automation_)), "Create UIAutomation"); }
  ~Service() { for (auto& [_, element] : elements_) release(element); release(automation_); }

  std::string execute(const std::string& action, const std::string& request) {
    if (action == "getDesktop") { IUIAutomationElement* root = rootElement(); std::string result = describe(root); release(root); return result; }
    if (action == "findElement") return findElement(request);
    if (action == "getChildren") return children(request);
    if (action == "click") return click(request);
    if (action == "setText") return setText(request);
    if (action == "releaseElement") return releaseElement(request);
    throw std::runtime_error("Unknown action.");
  }

 private:
  IUIAutomation* automation_ = nullptr;
  std::unordered_map<std::string, IUIAutomationElement*> elements_;

  IUIAutomationElement* rootElement() { IUIAutomationElement* root = nullptr; check(automation_->get_RootElement(&root), "Get root element"); return root; }

  std::string save(IUIAutomationElement* element) {
    GUID guid{}; check(CoCreateGuid(&guid), "Create element id");
    wchar_t buffer[40]{}; StringFromGUID2(guid, buffer, static_cast<int>(std::size(buffer)));
    std::string id = utf8(buffer);
    element->AddRef(); elements_[id] = element;
    return id;
  }

  std::string describe(IUIAutomationElement* element) {
    BSTR name = nullptr, automationId = nullptr, className = nullptr;
    CONTROLTYPEID controlType{}; int processId{}; BOOL enabled{}, offscreen{}; RECT rectangle{};
    check(element->get_CurrentName(&name), "Read element name");
    check(element->get_CurrentAutomationId(&automationId), "Read automation id");
    check(element->get_CurrentClassName(&className), "Read class name");
    check(element->get_CurrentControlType(&controlType), "Read control type");
    check(element->get_CurrentProcessId(&processId), "Read process id");
    check(element->get_CurrentIsEnabled(&enabled), "Read enabled state");
    check(element->get_CurrentIsOffscreen(&offscreen), "Read offscreen state");
    check(element->get_CurrentBoundingRectangle(&rectangle), "Read bounding rectangle");
    const std::string id = save(element);
    const std::string result = "{\"elementId\":\"" + escapeJson(id) + "\",\"name\":\"" + escapeJson(utf8(name ? name : L"")) + "\",\"automationId\":\"" + escapeJson(utf8(automationId ? automationId : L"")) + "\",\"className\":\"" + escapeJson(utf8(className ? className : L"")) + "\",\"controlType\":" + std::to_string(controlType) + ",\"processId\":" + std::to_string(processId) + ",\"isEnabled\":" + (enabled ? "true" : "false") + ",\"isOffscreen\":" + (offscreen ? "true" : "false") + ",\"boundingRectangle\":{\"left\":" + std::to_string(rectangle.left) + ",\"top\":" + std::to_string(rectangle.top) + ",\"width\":" + std::to_string(rectangle.right - rectangle.left) + ",\"height\":" + std::to_string(rectangle.bottom - rectangle.top) + "}}";
    SysFreeString(name); SysFreeString(automationId); SysFreeString(className);
    return result;
  }

  IUIAutomationElement* cached(const std::string& request) {
    const auto id = jsonString(request, "elementId");
    if (!id) throw std::runtime_error("elementId is required.");
    const auto found = elements_.find(*id);
    if (found == elements_.end()) throw std::runtime_error("Unknown or expired elementId. Find it again.");
    return found->second;
  }

  IUIAutomationElement* parent(const std::string& request) {
    const auto id = jsonString(request, "parentElementId");
    return id ? cached("{\"elementId\":\"" + *id + "\"}") : rootElement();
  }

  IUIAutomationCondition* condition(const std::string& request) {
    struct Candidate { PROPERTYID property; std::optional<std::string> value; };
    std::vector<Candidate> candidates = { { UIA_NamePropertyId, jsonString(request, "name") }, { UIA_AutomationIdPropertyId, jsonString(request, "automationId") }, { UIA_ClassNamePropertyId, jsonString(request, "className") } };
    std::vector<IUIAutomationCondition*> conditions;
    for (const auto& candidate : candidates) if (candidate.value && !candidate.value->empty()) {
      VARIANT value; VariantInit(&value); value.vt = VT_BSTR; value.bstrVal = SysAllocString(wide(*candidate.value).c_str());
      IUIAutomationCondition* item = nullptr; check(automation_->CreatePropertyCondition(candidate.property, value, &item), "Create property condition"); VariantClear(&value); conditions.push_back(item);
    }
    if (const auto kind = jsonString(request, "controlType")) {
      static const std::unordered_map<std::string, CONTROLTYPEID> types = {{"Button", UIA_ButtonControlTypeId}, {"Edit", UIA_EditControlTypeId}, {"Window", UIA_WindowControlTypeId}, {"MenuItem", UIA_MenuItemControlTypeId}, {"TabItem", UIA_TabItemControlTypeId}, {"Text", UIA_TextControlTypeId}, {"CheckBox", UIA_CheckBoxControlTypeId}, {"ComboBox", UIA_ComboBoxControlTypeId}, {"ListItem", UIA_ListItemControlTypeId}};
      const auto found = types.find(*kind); if (found == types.end()) throw std::runtime_error("Unknown controlType.");
      VARIANT value; VariantInit(&value); value.vt = VT_I4; value.lVal = found->second;
      IUIAutomationCondition* item = nullptr; check(automation_->CreatePropertyCondition(UIA_ControlTypePropertyId, value, &item), "Create control type condition"); conditions.push_back(item);
    }
    if (conditions.empty()) throw std::runtime_error("Provide name, automationId, className, or controlType.");
    IUIAutomationCondition* result = conditions.front();
    for (size_t index = 1; index < conditions.size(); ++index) { IUIAutomationCondition* combined = nullptr; check(automation_->CreateAndCondition(result, conditions[index], &combined), "Combine conditions"); release(result); release(conditions[index]); result = combined; }
    return result;
  }

  std::string findElement(const std::string& request) {
    IUIAutomationElement* scope = parent(request); IUIAutomationCondition* filter = condition(request); IUIAutomationElement* element = nullptr;
    const HRESULT result = scope->FindFirst(TreeScope_Descendants, filter, &element); release(scope); release(filter); check(result, "Find element");
    if (!element) return "null"; const std::string output = describe(element); release(element); return output;
  }

  std::string children(const std::string& request) {
    int limit = std::clamp(jsonInt(request, "limit").value_or(100), 1, 500); IUIAutomationTreeWalker* walker = nullptr; check(automation_->get_ControlViewWalker(&walker), "Get control walker");
    IUIAutomationElement* child = nullptr; check(walker->GetFirstChildElement(cached(request), &child), "Get first child"); std::string output = "["; bool first = true;
    while (child && limit-- > 0) { if (!first) output += ','; first = false; output += describe(child); IUIAutomationElement* next = nullptr; check(walker->GetNextSiblingElement(child, &next), "Get next sibling"); release(child); child = next; }
    release(child); release(walker); return output + "]";
  }

  std::string click(const std::string& request) {
    IUnknown* unknown = nullptr; HRESULT result = cached(request)->GetCurrentPattern(UIA_InvokePatternId, &unknown);
    if (SUCCEEDED(result) && unknown) { IUIAutomationInvokePattern* pattern = nullptr; check(unknown->QueryInterface(IID_PPV_ARGS(&pattern)), "Get invoke pattern"); release(unknown); check(pattern->Invoke(), "Invoke element"); release(pattern); return "{\"clicked\":true}"; }
    release(unknown); result = cached(request)->GetCurrentPattern(UIA_SelectionItemPatternId, &unknown);
    if (SUCCEEDED(result) && unknown) { IUIAutomationSelectionItemPattern* pattern = nullptr; check(unknown->QueryInterface(IID_PPV_ARGS(&pattern)), "Get selection pattern"); release(unknown); check(pattern->Select(), "Select element"); release(pattern); return "{\"clicked\":true}"; }
    release(unknown); result = cached(request)->GetCurrentPattern(UIA_TogglePatternId, &unknown);
    if (SUCCEEDED(result) && unknown) { IUIAutomationTogglePattern* pattern = nullptr; check(unknown->QueryInterface(IID_PPV_ARGS(&pattern)), "Get toggle pattern"); release(unknown); check(pattern->Toggle(), "Toggle element"); release(pattern); return "{\"clicked\":true}"; }
    throw std::runtime_error("Element supports neither Invoke, SelectionItem, nor Toggle.");
  }

  std::string setText(const std::string& request) {
    const auto text = jsonString(request, "text"); if (!text) throw std::runtime_error("text is required."); IUnknown* unknown = nullptr;
    check(cached(request)->GetCurrentPattern(UIA_ValuePatternId, &unknown), "Get value pattern"); IUIAutomationValuePattern* pattern = nullptr; check(unknown->QueryInterface(IID_PPV_ARGS(&pattern)), "Get value pattern"); release(unknown);
    BOOL readOnly{}; check(pattern->get_CurrentIsReadOnly(&readOnly), "Read edit state"); if (readOnly) { release(pattern); throw std::runtime_error("Element is read-only."); }
    const std::wstring value = wide(*text); check(pattern->SetValue(value.c_str()), "Set element text"); release(pattern); return "{\"set\":true}";
  }

  std::string releaseElement(const std::string& request) { const auto id = jsonString(request, "elementId"); if (!id) throw std::runtime_error("elementId is required."); const auto found = elements_.find(*id); if (found == elements_.end()) return "{\"released\":false}"; release(found->second); elements_.erase(found); return "{\"released\":true}"; }
};

void writeResponse(int id, bool ok, const std::string& result, const std::string& error = {}) {
  std::cout << "{\"id\":" << id << ",\"ok\":" << (ok ? "true" : "false");
  if (ok) std::cout << ",\"result\":" << result; else std::cout << ",\"error\":\"" << escapeJson(error) << "\"";
  std::cout << "}" << std::endl;
}
}

int main() {
  const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  if (FAILED(initialized)) { writeResponse(0, false, "", "COM initialization failed."); return 1; }
  try {
    Service service; std::string line;
    while (std::getline(std::cin, line)) {
      if (line.empty()) continue;
      const int id = jsonInt(line, "id").value_or(0);
      try { const auto action = jsonString(line, "action"); if (!action) throw std::runtime_error("action is required."); writeResponse(id, true, service.execute(*action, line)); }
      catch (const std::exception& error) { writeResponse(id, false, "", error.what()); }
    }
  } catch (const std::exception& error) { writeResponse(0, false, "", error.what()); CoUninitialize(); return 1; }
  CoUninitialize(); return 0;
}
