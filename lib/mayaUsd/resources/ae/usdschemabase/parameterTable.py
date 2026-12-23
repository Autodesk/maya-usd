# Copyright 2026 Autodesk
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
#

'''
Table of the parameters shown by a parameters section of the Attribute Editor.

Each row describes one parameter: its name, USD type, widget, choices or range,
default and where it is stored. The table holds data only. The code that shows
and writes the rows lives in parametersCustomControl.py.
'''

import collections

STORAGE_CUSTOM_DATA = 'customData'
STORAGE_PRIMVAR = 'primvar'

WIDGET_DROP_DOWN = 'dropDown'
WIDGET_SLIDER = 'slider'

# name:     the customData key, or the primvar name, depending on the storage.
# usdType:  the USD value type name, for example 'string'.
# widget:   one of the WIDGET_* constants.
# choices:  for a drop-down, a tuple of (value, label string key).
# range:    for a slider, the (minimum, maximum) pair.
# default:  the value shown when the parameter is not authored.
# storage:  STORAGE_CUSTOM_DATA or STORAGE_PRIMVAR.
# labelKey: the key, in the strings file, of the label of the parameter.
# annKey:   the key, in the strings file, of the tooltip of the parameter.
ParameterRow = collections.namedtuple(
    'ParameterRow',
    ['name', 'usdType', 'widget', 'choices', 'range', 'default', 'storage', 'labelKey', 'annKey'])

GAUSSIAN_SPLAT_DRAW_MODE = ParameterRow(
    name='AdskMayaGSplats:drawMode',
    usdType='string',
    widget=WIDGET_DROP_DOWN,
    choices=(
        ('followViewport', 'kLabelSplatDrawModeFollowViewport'),
        ('splats', 'kLabelSplatDrawModeGaussians'),
        ('points', 'kLabelSplatDrawModePoints'),
        ('splatsAndPoints', 'kLabelSplatDrawModeGaussiansAndPoints'),
        ('boundingBox', 'kLabelSplatDrawModeBoundingBox'),
    ),
    range=None,
    default='followViewport',
    storage=STORAGE_CUSTOM_DATA,
    labelKey='kLabelSplatDrawMode',
    annKey='kSplatDrawModeAnn')

# The percentage of the splats to draw, keeping the most important ones. 100 draws every splat.
GAUSSIAN_SPLAT_DENSITY = ParameterRow(
    name='AdskMayaGSplats:density',
    usdType='float',
    widget=WIDGET_SLIDER,
    choices=None,
    range=(0.0, 100.0),
    default=100.0,
    storage=STORAGE_CUSTOM_DATA,
    labelKey='kLabelSplatDensity',
    annKey='kSplatDensityAnn')

# The highest spherical harmonics degree of the splat colors to use, limited by the authored one.
GAUSSIAN_SPLAT_RADIANCE_QUALITY = ParameterRow(
    name='AdskMayaGSplats:radianceQuality',
    usdType='string',
    widget=WIDGET_DROP_DOWN,
    choices=(
        ('static', 'kLabelSplatRadianceQualityDiffuseOnly'),
        ('low', 'kLabelSplatRadianceQualityLow'),
        ('med', 'kLabelSplatRadianceQualityMedium'),
        ('high', 'kLabelSplatRadianceQualityFull'),
    ),
    range=None,
    default='high',
    storage=STORAGE_CUSTOM_DATA,
    labelKey='kLabelSplatRadianceQuality',
    annKey='kSplatRadianceQualityAnn')

# The rows of the Gaussian splat section, in display order.
GAUSSIAN_SPLAT_PARAMETERS = (
    GAUSSIAN_SPLAT_DRAW_MODE, GAUSSIAN_SPLAT_DENSITY, GAUSSIAN_SPLAT_RADIANCE_QUALITY)
