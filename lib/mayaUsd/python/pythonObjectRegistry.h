//
// Copyright 2022 Autodesk
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//
#ifndef USDMAYA_PYTHON_CLASS_REGISTRY_H
#define USDMAYA_PYTHON_CLASS_REGISTRY_H

#include <pxr/base/tf/pyUtils.h>
#include <pxr/pxr.h>
#include <pxr_python.h>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE

//---------------------------------------------------------------------------------------------
/// \brief Keeps track of registered Python classes and allows updating and unregistering them
//---------------------------------------------------------------------------------------------
class UsdMayaPythonObjectRegistry
{
protected:
    static const size_t UPDATED = 0xFFFFFFFF;

    // Registers or updates a Python class for the provided key.
    static size_t
    RegisterPythonObject(PXR_BOOST_PYTHON_NAMESPACE::object cl, const std::string& key);

    // Unregister a Python class for a given key. This will cause the associated factory function to
    // stop producing this Python class.
    static void
    UnregisterPythonObject(PXR_BOOST_PYTHON_NAMESPACE::object cl, const std::string& key);

    static PXR_BOOST_PYTHON_NAMESPACE::object GetPythonObject(size_t index)
    {
        return _sClassVec[index];
    }

    static bool IsPythonClass(PXR_BOOST_PYTHON_NAMESPACE::object cl);

    static std::string ClassName(PXR_BOOST_PYTHON_NAMESPACE::object cl);

private:
    // Static table of all registered Python classes, with associated index:
    typedef std::vector<PXR_BOOST_PYTHON_NAMESPACE::object> TClassVec;
    static TClassVec                                        _sClassVec;
    typedef std::map<std::string, size_t>                   TClassIndex;
    static TClassIndex                                      _sIndex;

    static void HookInterpreterExit();

public:
    // To be called when the Python interpreter exits.
    static void OnInterpreterExit();
};

//---------------------------------------------------------------------------------------------
/// \brief Validates the address handed to the Python constructor of a registry wrapper.
///
/// Registry factories create the C++ wrapper first and pass its address to the Python class,
/// whose constructor converts it back into a pointer. That constructor is callable from any
/// Python code, so it must only accept the address published by the factory that is currently
/// running, and only once.
//---------------------------------------------------------------------------------------------
template <typename T> class UsdMayaPythonWrapperHandshake
{
public:
    class Scope
    {
    public:
        explicit Scope(T* created)
            : _previous(_Current())
        {
            _Current() = created;
        }
        ~Scope() { _Current() = _previous; }

        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        T* _previous;
    };

    static T* Take(uintptr_t address)
    {
        T* expected = _Current();
        if (!expected || address != reinterpret_cast<uintptr_t>(expected)) {
            TfPyThrowRuntimeError("This class can only be instantiated by its registry.");
        }
        _Current() = nullptr;
        return expected;
    }

private:
    static T*& _Current()
    {
        thread_local T* current = nullptr;
        return current;
    }
};

PXR_NAMESPACE_CLOSE_SCOPE

#endif
