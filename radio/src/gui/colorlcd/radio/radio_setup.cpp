/*
 * Copyright (C) EdgeTX
 *
 * Based on code named
 *   opentx - https://github.com/opentx/opentx
 *   th9x - http://code.google.com/p/th9x
 *   er9x - http://code.google.com/p/er9x
 *   gruvin9x - http://code.google.com/p/gruvin9x
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */


#include "radio_setup.h"

#include "choice.h"
#include "dialog.h"
#include "edgetx.h"
#include "warning_checks.h"
#include "getset_helpers.h"
#include "hal/adc_driver.h"
#include "hal/audio_driver.h"
#include "hal/usb_driver.h"
#include "input_mapping.h"
#include "key_shortcuts.h"
#include "numberedit.h"
#include "page.h"
#include "quick_menu_favorites.h"
#include "slider.h"
#include "storage/modelslist.h"
#include "sourcechoice.h"
#include "tasks/mixer_task.h"
#include "textedit.h"
#include "toggleswitch.h"

#define SET_DIRTY() storageDirty(EE_GENERAL)

static const lv_coord_t col_two_dsc[] = {LV_GRID_FR(19), LV_GRID_FR(21),
                                         LV_GRID_TEMPLATE_LAST};
static const lv_coord_t row_dsc[] = {LV_GRID_CONTENT, LV_GRID_TEMPLATE_LAST};

class DateNumberEdit : public NumberEdit
{
 public:
  DateNumberEdit(Window* parent, coord_t x, coord_t y, int vmin, int vmax, bool leading0,
                  std::function<int()> getValue,
                  std::function<void(int)> setValue) :
      NumberEdit(parent, {x, y, DT_EDT_W, 0}, vmin, vmax,
                [=]() {
                  if (isEditing) return editValue;
                  return getValue();
                },
                [=](int newValue) {
                  if (isEditing)
                    editValue = newValue;
                })
  {
    if (leading0)
      setDisplayHandler([](int32_t value) { return formatNumberAsString(value, LEADING0, 2); });
    setOnEditStartHandler([=]() {
      isEditing = true;
      editValue = getValue();
    });
    setOnEditedHandler([=](int newValue) {
      isEditing = false;
      setValue(newValue);
    });
}

  static LAYOUT_ORIENTATION(DT_EDT_W, EdgeTxStyles::EDIT_FLD_WIDTH_NARROW, LAYOUT_SCALE(52))

 protected:
  int editValue;
  bool isEditing = false;

  void checkEvents() override
  {
    if (!isEditing)
      NumberEdit::checkEvents();
  }
};

class DateTimeWindow : public Window
{
 public:
  DateTimeWindow(Window* parent, const rect_t& rect) :
      Window(parent, rect)
  {
    padAll(PAD_ZERO);
    build();
  }

  void checkEvents() override
  {
    Window::checkEvents();

    if (get_tmr10ms() - lastRefresh >= 10) {
      lastRefresh = get_tmr10ms();
      gettime(&m_tm);
    }
  }

  static constexpr coord_t DT_Y2 = PAD_TINY + EdgeTxStyles::UI_ELEMENT_HEIGHT + PAD_MEDIUM;

 protected:
  bool init = false;
  struct gtm m_tm;
  tmr10ms_t lastRefresh = 0;
  NumberEdit* day = nullptr;

  int8_t daysInMonth()
  {
    static const int8_t dmon[] = {31, 28, 31, 30, 31, 30,
                                  31, 31, 30, 31, 30, 31};
    int16_t year = TM_YEAR_BASE + m_tm.tm_year;
    int8_t days_in_month = dmon[m_tm.tm_mon];
    if ((m_tm.tm_mon == 1) &&
        (((year % 4 == 0) && (year % 100 != 0)) || (year % 400 == 0)))
      days_in_month += 1;
    return days_in_month;
  }

  void setDaysInMonth()
  {
    if (day) {
      day->setMax(daysInMonth());
      if (m_tm.tm_mday > day->getMax()) {
        // Update stored day value if > actual days in month
        // Will be written to RTC via SET_LOAD_DATETIME call after returning
        // UI will update on next iteration of checkEvents
        m_tm.tm_mday = day->getMax();
      }
    }
  }

  void build()
  {
    gettime(&m_tm);

    // Date
    new StaticText(this, rect_t{PAD_TINY, PAD_TINY + PAD_MEDIUM, SubPage::EDT_X - PAD_TINY - PAD_SMALL, EdgeTxStyles::STD_FONT_HEIGHT}, STR_DATE);
    new DateNumberEdit(this, SubPage::EDT_X, PAD_TINY, 2023, 2037, false,
        [=]() -> int32_t { return TM_YEAR_BASE + m_tm.tm_year; },
        [=](int32_t newValue) {
          m_tm.tm_year = newValue - TM_YEAR_BASE;
          setDaysInMonth();
          SET_LOAD_DATETIME(&m_tm);
        });

    new DateNumberEdit(this, SubPage::EDT_X + DateNumberEdit::DT_EDT_W + PAD_TINY, PAD_TINY, 1, 12, false,
        [=]() -> int32_t { return 1 + m_tm.tm_mon; },
        [=](int32_t newValue) {
          m_tm.tm_mon = newValue - 1;
          setDaysInMonth();
          SET_LOAD_DATETIME(&m_tm);
        });

    day = new DateNumberEdit(this, SubPage::EDT_X + 2 * DateNumberEdit::DT_EDT_W + PAD_SMALL, PAD_TINY, 1, daysInMonth(), true,
        [=]() -> int32_t { return m_tm.tm_mday; },
        [=](int32_t newValue) {
          m_tm.tm_mday = newValue;
          SET_LOAD_DATETIME(&m_tm);
        });

    // Time
    new StaticText(this, rect_t{PAD_TINY, DT_Y2 + PAD_MEDIUM, SubPage::EDT_X - PAD_TINY - PAD_SMALL, EdgeTxStyles::STD_FONT_HEIGHT}, STR_TIME);
    new DateNumberEdit(this, SubPage::EDT_X, DT_Y2, 0, 23, true,
        [=]() -> int32_t { return m_tm.tm_hour; },
        [=](int32_t newValue) {
          m_tm.tm_hour = newValue;
          SET_LOAD_DATETIME(&m_tm);
        });

    new DateNumberEdit(this, SubPage::EDT_X + DateNumberEdit::DT_EDT_W + PAD_TINY, DT_Y2, 0, 59, true,
        [=]() -> int32_t { return m_tm.tm_min; },
        [=](int32_t newValue) {
          m_tm.tm_min = newValue;
          SET_LOAD_DATETIME(&m_tm);
        });

    new DateNumberEdit(this, SubPage::EDT_X + DateNumberEdit::DT_EDT_W * 2 + PAD_SMALL, DT_Y2, 0, 59, true,
        [=]() -> int32_t { return m_tm.tm_sec; },
        [=](int32_t newValue) {
          m_tm.tm_sec = newValue;
          SET_LOAD_DATETIME(&m_tm);
        });
  }
};

class ControlTextOverride : public StaticText
{
 public:
  ControlTextOverride(Window* parent, coord_t x, coord_t y, FunctionsActive func) :
        StaticText(parent, {x + XO, y + PAD_MEDIUM, 0, 0}, STR_SF_OVERRIDDEN, COLOR_THEME_WARNING_INDEX, FONT_SZ), func(func)
  {
    hide();
  }

  void checkEvents() override
  {
    show(isFunctionActive(func));
  }

  static LAYOUT_SIZE(FONT_SZ, FONT(STD), FONT(XS))
  static LAYOUT_ORIENTATION(XO, PAD_LARGE * 12, PAD_LARGE * 8)

 protected:
  FunctionsActive func;
};

#if defined(AUDIO)
const static SetupLineDef soundPageSetupLines[] = {
  {
    // Beeps mode
    STR_DEF(STR_MODE),
    [](Window* parent, coord_t x, coord_t y) {
      new Choice(parent, {x, y, 0, 0}, STR_VBEEPMODE, -2, 1,
                 GET_SET_DEFAULT(g_eeGeneral.beepMode));
    }
  },
  {
    // Main volume
    STR_DEF(STR_VOLUME),
    [](Window* parent, coord_t x, coord_t y) {
      (new Slider(parent, lv_pct(50), -VOLUME_LEVEL_DEF,
                  VOLUME_LEVEL_MAX - VOLUME_LEVEL_DEF,
                  GET_SET_DEFAULT(g_eeGeneral.speakerVolume)))->setPos(x, y);
    }
  },
  {
    // Beeps volume
    STR_DEF(STR_BEEP_VOLUME),
    [](Window* parent, coord_t x, coord_t y) {
      (new Slider(parent, lv_pct(50), -2, +2,
                  GET_SET_DEFAULT(g_eeGeneral.beepVolume)))->setPos(x, y);
    }
  },
  {
    // Beeps length
    STR_DEF(STR_BEEP_LENGTH),
    [](Window* parent, coord_t x, coord_t y) {
      (new Slider(parent, lv_pct(50), -2, +2,
                  GET_SET_DEFAULT(g_eeGeneral.beepLength)))->setPos(x, y);
    }
  },
  {
    // Beeps pitch
    STR_DEF(STR_BEEP_PITCH),
    [](Window* parent, coord_t x, coord_t y) {
      auto edit = new NumberEdit(parent, rect_t{x, y, EdgeTxStyles::EDIT_FLD_WIDTH_NARROW, 0}, 0, 300,
                                GET_DEFAULT(15 * g_eeGeneral.speakerPitch),
                                [=](int32_t newValue) {
                                  g_eeGeneral.speakerPitch = newValue / 15;
                                  SET_DIRTY();
                                });
      edit->setStep(15);
      edit->setPrefix("+");
      edit->setSuffix("Hz");
    }
  },
  {
    // Wav volume
    STR_DEF(STR_WAV_VOLUME),
    [](Window* parent, coord_t x, coord_t y) {
      (new Slider(parent, lv_pct(50), -2, +2,
                 GET_SET_DEFAULT(g_eeGeneral.wavVolume)))->setPos(x, y);
    }
  },
  {
    // Background volume
    STR_DEF(STR_BG_VOLUME),
    [](Window* parent, coord_t x, coord_t y) {
      (new Slider(parent, lv_pct(50), -2, +2,
                  GET_SET_DEFAULT(g_eeGeneral.backgroundVolume)))->setPos(x, y);
    }
  },
  {
    // Volume source
    STR_DEF(STR_CONTROL),
    [](Window* parent, coord_t x, coord_t y) {
      auto choice = new SourceChoice(parent, {x, y, 0, 0},
              [=]() { return g_eeGeneral.volumeSrc; },
              [=](SourceRef ref) { g_eeGeneral.volumeSrc = ref; SET_DIRTY(); }, true);
      choice->setAvailableHandler(isSourceAvailableForBacklightOrVolume);
      new ControlTextOverride(parent, x, y, FUNCTION_VOLUME);
      }
  },
#if defined(KCX_BTAUDIO)
  {
    STR_DEF(STR_BTAUDIO),
    [](Window* parent, coord_t x, coord_t y) {
      new TextButton(parent, {x, y, 0, 0}, STR_PAIRING, [=]() {
        btAudioConnect();
        return 0;
      });
    }
  },
#endif
  {nullptr, nullptr},
};
#endif

#if defined(VARIO)
const static SetupLineDef varioPageSetupLines[] = {
  {
    // Vario volume
    STR_DEF(STR_VOLUME),
    [](Window* parent, coord_t x, coord_t y) {
      (new Slider(parent, lv_pct(50), -2, +2,
                  GET_SET_DEFAULT(g_eeGeneral.varioVolume)))->setPos(x, y);
    }
  },
  {
    STR_DEF(STR_PITCH_AT_ZERO),
    [](Window* parent, coord_t x, coord_t y) {
      auto edit = new NumberEdit(
          parent, {x, y, EdgeTxStyles::EDIT_FLD_WIDTH_NARROW, 0}, VARIO_FREQUENCY_ZERO - 400, VARIO_FREQUENCY_ZERO + 400,
          GET_DEFAULT(VARIO_FREQUENCY_ZERO + (g_eeGeneral.varioPitch * 10)),
          SET_VALUE(g_eeGeneral.varioPitch,
                    (newValue - VARIO_FREQUENCY_ZERO) / 10));
      edit->setStep(10);
      edit->setSuffix("Hz");
    }
  },
  {
    STR_DEF(STR_PITCH_AT_MAX),
    [](Window* parent, coord_t x, coord_t y) {
      auto edit = new NumberEdit(
          parent, {x, y, EdgeTxStyles::EDIT_FLD_WIDTH_NARROW, 0}, 900, 2500,
          GET_DEFAULT(VARIO_FREQUENCY_ZERO + (g_eeGeneral.varioPitch * 10) +
                      VARIO_FREQUENCY_RANGE + (g_eeGeneral.varioRange * 10)),
          SET_VALUE(
              g_eeGeneral.varioRange,
              (newValue - VARIO_FREQUENCY_ZERO - VARIO_FREQUENCY_RANGE) / 10 -
                  g_eeGeneral.varioPitch));
      edit->setStep(10);
      edit->setSuffix("Hz");
    }
  },
  {
    STR_DEF(STR_REPEAT_AT_ZERO),
    [](Window* parent, coord_t x, coord_t y) {
      auto edit = new NumberEdit(
          parent, {x, y, EdgeTxStyles::EDIT_FLD_WIDTH_NARROW, 0}, 200, 1000,
          GET_DEFAULT(VARIO_REPEAT_ZERO + (g_eeGeneral.varioRepeat * 10)),
          SET_VALUE(g_eeGeneral.varioRepeat,
                    (newValue - VARIO_REPEAT_ZERO) / 10));
      edit->setStep(10);
      edit->setSuffix("ms");
    }
  },
  {nullptr, nullptr},
};
#endif

#if defined(HAPTIC)
const static SetupLineDef hapticPageSetupLines[] = {
  {
    // Haptic mode
    STR_DEF(STR_MODE),
    [](Window* parent, coord_t x, coord_t y) {
      new Choice(parent, {x, y, 0, 0}, STR_VBEEPMODE, -2, 1,
                 GET_SET_DEFAULT(g_eeGeneral.hapticMode));
    }
  },
  {
    // Haptic duration
    STR_DEF(STR_LENGTH),
    [](Window* parent, coord_t x, coord_t y) {
      (new Slider(parent, lv_pct(50), -2, +2,
                  GET_SET_DEFAULT(g_eeGeneral.hapticLength)))->setPos(x, y);
    }
  },
  {
    // Haptic strength
    STR_DEF(STR_STRENGTH),
    [](Window* parent, coord_t x, coord_t y) {
      (new Slider(parent, lv_pct(50), -2, +2,
                  GET_SET_DEFAULT(g_eeGeneral.hapticStrength)))->setPos(x, y);
    }
  },
  {nullptr, nullptr},
};
#endif

const static SetupLineDef alarmsPageSetupLines[] = {
  {
    // Battery warning
    STR_DEF(STR_BATTERYWARNING),
    [](Window* parent, coord_t x, coord_t y) {
      auto edit = new NumberEdit(parent, {x, y, EdgeTxStyles::EDIT_FLD_WIDTH_NARROW, 0}, 30, 120,
                                GET_SET_DEFAULT(g_eeGeneral.vBatWarn), PREC1);
      edit->setSuffix("V");
    }
  },
  {
    // Inactivity alarm
    STR_DEF(STR_INACTIVITYALARM),
    [](Window* parent, coord_t x, coord_t y) {
      auto edit = new NumberEdit(parent, {x, y, EdgeTxStyles::EDIT_FLD_WIDTH_NARROW * 3 / 2, 0}, 0, 250,
                                 GET_SET_DEFAULT(g_eeGeneral.inactivityTimer));

      edit->setDisplayHandler([=](int value) -> std::string {
        std::string suffix(STR_MINUTE_PLURAL2);
        if (value == 1) {
          suffix = std::string(STR_MINUTE_SINGULAR);
        } else if (value < g_use_plural2) {
          const int secondDecimal = (value / 10) % 10;
          if (secondDecimal != 1) {
            const int firstDecimal = value % 10;
            if (firstDecimal) {
              if (firstDecimal < g_min_plural2 &&
                  firstDecimal == g_use_singular_in_plural) {
                suffix = std::string(STR_MINUTE_SINGULAR);
              } else if (firstDecimal <= g_max_plural2 &&
                        firstDecimal != g_use_plural2_special_case) {
                suffix = std::string(STR_MINUTE_PLURAL1);
              }
            }
          }
        }
        suffix = " " + suffix;
        return formatNumberAsString(value, 0, 0, nullptr, suffix.c_str());
      });
    }
  },
  {
    // Alarms warning
    STR_DEF(STR_ALARMWARNING),
    [](Window* parent, coord_t x, coord_t y) {
      new ToggleSwitch(parent, {x, y, 0, 0},
                       GET_SET_INVERTED(g_eeGeneral.disableAlarmWarning));
    }
  },
  {
    // RSSI shutdown alarm
    STR_DEF(STR_RSSI_SHUTDOWN_ALARM),
    [](Window* parent, coord_t x, coord_t y) {
      new ToggleSwitch(parent, {x, y, 0, 0},
                       GET_SET_INVERTED(g_eeGeneral.disableRssiPoweroffAlarm));
    }
  },
  {
    // Trainer shutdown alarm
    STR_DEF(STR_TRAINER_SHUTDOWN_ALARM),
    [](Window* parent, coord_t x, coord_t y) {
      new ToggleSwitch(parent, {x, y, 0, 0},
                       GET_SET_INVERTED(g_eeGeneral.disableTrainerPoweroffAlarm));
    }
  },
  {nullptr, nullptr},
};

class BacklightSlider : public Slider
{
 public:
  BacklightSlider(Window* parent, coord_t x, coord_t y,
                  std::function<int()> getValue,
                  std::function<void(int)> setValue) :
          Slider(parent, LV_PCT(50), BACKLIGHT_LEVEL_MIN, BACKLIGHT_LEVEL_MAX,
                 getValue, setValue)
  {
    setPos(x, y);
    updateMsg.subscribe(Messaging::REFRESH, [=](uint32_t param) { update(); });
  }

 protected:
  Messaging updateMsg;
};

const static SetupLineDef backlightSetupLines[] = {
  {
    // Backlight mode
    STR_DEF(STR_MODE),
    [](Window* parent, coord_t x, coord_t y) {
      auto blMode = new Choice(
          parent, {x, y, 0, 0}, STR_VBLMODE, e_backlight_mode_off, e_backlight_mode_on,
          GET_DEFAULT(g_eeGeneral.backlightMode), [=](int32_t newValue) {
            g_eeGeneral.backlightMode = newValue;
            Messaging::send(Messaging::REFRESH);
            SET_DIRTY();
          });

      blMode->setAvailableHandler(
          [=](int newValue) { return newValue != e_backlight_mode_off; });
    }
  },
  {
    // Delay
    STR_DEF(STR_BACKLIGHT_TIMER),
    [](SetupLine* parent, coord_t x, coord_t y) {
      parent->setupMsg.subscribe(Messaging::REFRESH, [=](uint32_t param) {
        parent->show(g_eeGeneral.backlightMode != e_backlight_mode_on);
        resetBacklightTimeout();
      });
      auto edit =
          new NumberEdit(parent, {x, y, EdgeTxStyles::EDIT_FLD_WIDTH_NARROW, 0}, 5, 600,
                        GET_DEFAULT(g_eeGeneral.lightAutoOff * 5),
                        SET_VALUE(g_eeGeneral.lightAutoOff, newValue / 5));
      edit->setStep(5);
      edit->setSuffix("s");
      parent->show(g_eeGeneral.backlightMode != e_backlight_mode_on);
    }
  },
  {
    // Backlight ON bright
    STR_DEF(STR_BLONBRIGHTNESS),
    [](Window* parent, coord_t x, coord_t y) {
      new BacklightSlider(
          parent, x, y,
          [=]() -> int32_t {
            return BACKLIGHT_LEVEL_MAX - g_eeGeneral.backlightBright;
          },
          [=](int32_t newValue) {
            if (newValue >= g_eeGeneral.blOffBright ||
                g_eeGeneral.backlightMode == e_backlight_mode_on) {
              g_eeGeneral.backlightBright = BACKLIGHT_LEVEL_MAX - newValue;
            } else {
              g_eeGeneral.backlightBright =
                  BACKLIGHT_LEVEL_MAX - g_eeGeneral.blOffBright;
              Messaging::send(Messaging::REFRESH);
            }
            SET_DIRTY();
          });
}
  },
  {
    // Backlight OFF bright
    STR_DEF(STR_BLOFFBRIGHTNESS),
    [](Window* parent, coord_t x, coord_t y) {
      new BacklightSlider(
          parent, x, y,
          GET_DEFAULT(g_eeGeneral.blOffBright),
          [=](int32_t newValue) {
            int32_t onBright = BACKLIGHT_LEVEL_MAX - g_eeGeneral.backlightBright;
            if (newValue <= onBright ||
                g_eeGeneral.backlightMode == e_backlight_mode_off) {
              g_eeGeneral.blOffBright = newValue;
            } else {
              g_eeGeneral.blOffBright = onBright;
              Messaging::send(Messaging::REFRESH);
            }
            SET_DIRTY();
          });
}
  },
#if defined(KEYS_BACKLIGHT_GPIO)
  {
    // Keys backlight
    STR_DEF(STR_KEYS_BACKLIGHT),
    [](Window* parent, coord_t x, coord_t y) {
      new ToggleSwitch(parent, {x, y, 0, 0},
                       GET_SET_DEFAULT(g_eeGeneral.keysBacklight));
    }
  },
#endif
  {
    // Backlight/Brightness source
    STR_DEF(STR_CONTROL),
    [](Window* parent, coord_t x, coord_t y) {
      auto choice = new SourceChoice(parent, {x, y, 0, 0},
              [=]() { return g_eeGeneral.backlightSrc; },
              [=](SourceRef ref) { g_eeGeneral.backlightSrc = ref; SET_DIRTY(); }, true);
      choice->setAvailableHandler(isSourceAvailableForBacklightOrVolume);
      new ControlTextOverride(parent, x, y, FUNCTION_BACKLIGHT);
    }
  },
  {
    // Flash beep
    STR_DEF(STR_ALARM),
    [](Window* parent, coord_t x, coord_t y) {
      new ToggleSwitch(parent, {x, y, 0, 0}, GET_SET_DEFAULT(g_eeGeneral.alarmsFlash));
    }
  },
  {nullptr, nullptr},
};

#if defined(STATUS_LED_COLORS)
const static SetupLineDef statusLedSetupLines[] = {
#if defined(STATUS_LED_PWM)
  {
    // Status LED brightness
    STR_DEF(STR_BRIGHTNESS),
    [](Window* parent, coord_t x, coord_t y) {
      constexpr int step = STATUS_LED_BRIGHT_MAX / STATUS_LED_BRIGHT_STEPS;
      (new Slider(parent, lv_pct(50), 1, STATUS_LED_BRIGHT_STEPS,
                  GET_DEFAULT((STATUS_LED_BRIGHT_MAX - g_eeGeneral.statusLedDim + step / 2) / step),
                  [](int32_t newValue) {
                    g_eeGeneral.statusLedDim = STATUS_LED_BRIGHT_MAX - newValue * step;
                    SET_DIRTY();
                  }))->setPos(x, y);
    }
  },
  {
    // Status LED brightness source
    STR_DEF(STR_CONTROL),
    [](Window* parent, coord_t x, coord_t y) {
      auto choice = new SourceChoice(parent, {x, y, 0, 0},
              [=]() { return g_eeGeneral.statusLedSrc; },
              [=](SourceRef ref) { g_eeGeneral.statusLedSrc = ref; SET_DIRTY(); }, true);
      choice->setAvailableHandler(isSourceAvailableForBacklightOrVolume);
    }
  },
#endif
  {
    // Colour shown while an error is displayed
    STR_DEF(STR_STATUS_LED_ERROR),
    [](Window* parent, coord_t x, coord_t y) {
      auto choice = new Choice(parent, {x, y, 0, 0}, STR_STATUS_LED_COLORS,
                 STATUS_LED_COLOR_RED, STATUS_LED_COLOR_BLUE,
                 GET_DEFAULT(statusLedPhaseColor(STATUS_LED_PHASE_ERROR)),
                 [](int32_t newValue) {
                   g_eeGeneral.statusLedError = newValue;
                   SET_DIRTY();
                 });
      choice->setAvailableHandler(statusLedColorAvailable);
    }
  },
  {
    // Colour shown when the radio is ready but not transmitting
    STR_DEF(STR_STATUS_LED_READY),
    [](Window* parent, coord_t x, coord_t y) {
      auto choice = new Choice(parent, {x, y, 0, 0}, STR_STATUS_LED_COLORS,
                 STATUS_LED_COLOR_RED, STATUS_LED_COLOR_BLUE,
                 GET_DEFAULT(statusLedPhaseColor(STATUS_LED_PHASE_READY)),
                 [](int32_t newValue) {
                   g_eeGeneral.statusLedReady = newValue;
                   SET_DIRTY();
                 });
      choice->setAvailableHandler(statusLedColorAvailable);
    }
  },
  {
    // Colour shown while a module is on air
    STR_DEF(STR_STATUS_LED_EMIT),
    [](Window* parent, coord_t x, coord_t y) {
      auto choice = new Choice(parent, {x, y, 0, 0}, STR_STATUS_LED_COLORS,
                 STATUS_LED_COLOR_RED, STATUS_LED_COLOR_BLUE,
                 GET_DEFAULT(statusLedPhaseColor(STATUS_LED_PHASE_EMIT)),
                 [](int32_t newValue) {
                   g_eeGeneral.statusLedEmit = newValue;
                   SET_DIRTY();
                 });
      choice->setAvailableHandler(statusLedColorAvailable);
    }
  },
  {nullptr, nullptr},
};
#endif

const static SetupLineDef gpsPageSetupLines[] = {
  {
    // Timezone
    STR_DEF(STR_TIMEZONE),
    [](Window* parent, coord_t x, coord_t y) {
      auto tz = new NumberEdit(parent, {x, y, EdgeTxStyles::EDIT_FLD_WIDTH_NARROW, 0}, minTimezone(), maxTimezone(),
                              []() {
                                return timezoneIndex(g_eeGeneral.timezone, g_eeGeneral.timezoneMinutes);
                              },
                              [](int newTz) {
                                g_eeGeneral.timezone = timezoneHour(newTz);
                                g_eeGeneral.timezoneMinutes =
                                    timezoneMinute(newTz);
                                SET_DIRTY();
                              });
      tz->setDisplayHandler([](int32_t tz) { return timezoneDisplay(tz); });
    }
  },
  {
    // Adjust RTC (from telemetry)
    STR_DEF(STR_ADJUST_RTC),
    [](Window* parent, coord_t x, coord_t y) {
      new ToggleSwitch(parent, {x, y, 0, 0}, GET_SET_DEFAULT(g_eeGeneral.adjustRTC));
    }
  },
  {
    // GPS format
    STR_DEF(STR_GPS_COORDS_FORMAT),
    [](Window* parent, coord_t x, coord_t y) {
      new Choice(parent, {x, y, 0, 0}, STR_GPSFORMAT, 0, 1,
                 GET_SET_DEFAULT(g_eeGeneral.gpsFormat));
    }
  },
  {nullptr, nullptr},
};

static void viewOption(Window* parent, coord_t x, coord_t y,
                std::function<uint8_t()> getValue,
                std::function<void(uint8_t)> setValue, uint8_t modelOption)
{
  new ToggleSwitch(parent, {x, y, 0, 0}, getValue, setValue);
  if (modelOption != OVERRIDE_GLOBAL) {
    std::string s(STR_MODEL);
    s += " - ";
    s += STR_ADCFILTERVALUES[modelOption];
    new StaticText(parent, {x + ToggleSwitch::TOGGLE_W + PAD_MEDIUM, y + PAD_SMALL + 1, 0, 0}, s.c_str(), COLOR_THEME_SECONDARY1_INDEX);
  }
}

const static SetupLineDef viewOptionsPageSetupLines[] = {
  {
    STR_DEF(STR_RADIO_MENU_TABS), nullptr,
  },
  {
    STR_DEF(STR_MAIN_MENU_THEMES),
    [](Window* parent, coord_t x, coord_t y) {
      viewOption(parent, x, y,
                GET_SET_INVERTED(g_eeGeneral.radioThemesDisabled),
                g_model.radioThemesDisabled);
    }
  },
  {
    STR_DEF(STR_MENUSPECIALFUNCS),
    [](Window* parent, coord_t x, coord_t y) {
      viewOption(parent, x, y,
                GET_SET_INVERTED(g_eeGeneral.radioGFDisabled),
                g_model.radioGFDisabled);
    }
  },
  {
    STR_DEF(STR_MENUTRAINER),
    [](Window* parent, coord_t x, coord_t y) {
      viewOption(parent, x, y,
                GET_SET_INVERTED(g_eeGeneral.radioTrainerDisabled),
                g_model.radioTrainerDisabled);
    }
  },
  {
    STR_DEF(STR_MODEL_MENU_TABS), nullptr,
  },
#if defined(HELI)
  {
    STR_DEF(STR_MENUHELISETUP),
    [](Window* parent, coord_t x, coord_t y) {
      viewOption(parent, x, y,
                GET_SET_INVERTED(g_eeGeneral.modelHeliDisabled),
                g_model.modelHeliDisabled);
    }
  },
#endif
#if defined(FLIGHT_MODES)
  {
    STR_DEF(STR_MENUFLIGHTMODES),
    [](Window* parent, coord_t x, coord_t y) {
      viewOption(parent, x, y,
                GET_SET_INVERTED(g_eeGeneral.modelFMDisabled),
                g_model.modelFMDisabled);
    }
  },
#endif
#if defined(GVARS)
  {
    STR_DEF(STR_MENU_GLOBAL_VARS),
    [](Window* parent, coord_t x, coord_t y) {
      viewOption(parent, x, y,
                GET_SET_INVERTED(g_eeGeneral.modelGVDisabled),
                g_model.modelGVDisabled);
    }
  },
#endif
  {
    STR_DEF(STR_MENUCURVES),
    [](Window* parent, coord_t x, coord_t y) {
      viewOption(parent, x, y,
                GET_SET_INVERTED(g_eeGeneral.modelCurvesDisabled),
                g_model.modelCurvesDisabled);
    }
  },
  {
    STR_DEF(STR_MENULOGICALSWITCHES),
    [](Window* parent, coord_t x, coord_t y) {
      viewOption(parent, x, y,
                GET_SET_INVERTED(g_eeGeneral.modelLSDisabled),
                g_model.modelLSDisabled);
    }
  },
  {
    STR_DEF(STR_MENUCUSTOMFUNC),
    [](Window* parent, coord_t x, coord_t y) {
      viewOption(parent, x, y,
                GET_SET_INVERTED(g_eeGeneral.modelSFDisabled),
                g_model.modelSFDisabled);
    }
  },
#if defined(LUA_MODEL_SCRIPTS)
  {
    STR_DEF(STR_MENUCUSTOMSCRIPTS),
    [](Window* parent, coord_t x, coord_t y) {
      viewOption(parent, x, y,
                GET_SET_INVERTED(g_eeGeneral.modelCustomScriptsDisabled),
                g_model.modelCustomScriptsDisabled);
    }
  },
#endif
  {
    STR_DEF(STR_MENUTELEMETRY),
    [](Window* parent, coord_t x, coord_t y) {
      viewOption(parent, x, y,
                GET_SET_INVERTED(g_eeGeneral.modelTelemetryDisabled),
                g_model.modelTelemetryDisabled);
    }
  },
  {nullptr, nullptr},
};

const static SetupLineDef manageModelsSetupLines[] = {
  {
    // Model quick select
    STR_DEF(STR_MODEL_QUICK_SELECT),
    [](Window* parent, coord_t x, coord_t y) {
      new ToggleSwitch(parent, {x, y, 0, 0},
                      GET_SET_DEFAULT(g_eeGeneral.modelQuickSelect));
    }
  },
  {
    // Label single/multi select
    STR_DEF(STR_LABELS_SELECT),
    [](Window* parent, coord_t x, coord_t y) {
      new Choice(parent, {x, y, 0, 0}, STR_LABELS_SELECT_MODE, 0, 1,
                GET_DEFAULT(g_eeGeneral.labelSingleSelect),
                [=](int newValue) {
                  g_eeGeneral.labelSingleSelect = newValue;
                  modelCellManager.clearFilter();
                  Messaging::send(Messaging::REFRESH);
                  SET_DIRTY();
                });
    }
  },
  {
    // Label multi select matching mode
    STR_DEF(STR_LABELS_MATCH),
    [](SetupLine* parent, coord_t x, coord_t y) {
      parent->setupMsg.subscribe(Messaging::REFRESH, [=](uint32_t param) {
        parent->show(!g_eeGeneral.labelSingleSelect);
      });
      new Choice(parent, {x, y, 0, 0}, STR_LABELS_MATCH_MODE, 0, 1,
                GET_DEFAULT(g_eeGeneral.labelMultiMode),
                [=](int newValue) {
                  g_eeGeneral.labelMultiMode = newValue;
                  Messaging::send(Messaging::REFRESH);
                  SET_DIRTY();
                });
      parent->show(!g_eeGeneral.labelSingleSelect);
    }
  },
  {
    // Favorites multi select matching mode
    STR_DEF(STR_FAV_MATCH),
    [](SetupLine* parent, coord_t x, coord_t y) {
      parent->setupMsg.subscribe(Messaging::REFRESH, [=](uint32_t param) {
        parent->show(!g_eeGeneral.labelSingleSelect && (g_eeGeneral.labelMultiMode != 0));
      });
      new Choice(parent, {x, y, 0, 0}, STR_FAV_MATCH_MODE, 0, 1,
                GET_SET_DEFAULT(g_eeGeneral.favMultiMode));
      parent->show(!g_eeGeneral.labelSingleSelect && (g_eeGeneral.labelMultiMode != 0));
    }
  },
  {nullptr, nullptr},
};

const static SetupLineDef setupLines[] = {
  {
    // Have only one log per day
    STR_DEF(STR_ONE_LOG_PER_DAY),
    [](Window* parent, coord_t x, coord_t y) {
      new ToggleSwitch(parent, {x, y, 0, 0}, GET_SET_DEFAULT(g_eeGeneral.oneLogPerDay));
    }
  },
  {
    // Splash screen
    STR_DEF(STR_SPLASHSCREEN),
    [](Window* parent, coord_t x, coord_t y) {
      new Choice(
          parent, {x, y, 0, 0}, STR_SPLASHSCREEN_DELAYS, 0, 7,
          [=]() -> int32_t { return 3 - g_eeGeneral.splashMode; },
          [=](int32_t newValue) {
            g_eeGeneral.splashMode = 3 - newValue;
            SET_DIRTY();
          });
    }
  },
  {
    // Play startup sound
    STR_DEF(STR_PLAY_HELLO),
    [](Window* parent, coord_t x, coord_t y) {
      new ToggleSwitch(parent, {x, y, 0, 0}, GET_SET_INVERTED(g_eeGeneral.dontPlayHello));
    }
  },
#if defined(PWR_BUTTON_PRESS) && !defined(PWR_BUTTON_MANAGED)
  {
    // Pwr Off Delay
    STR_DEF(STR_PWR_OFF_DELAY),
    [](Window* parent, coord_t x, coord_t y) {
      new Choice(
          parent, {x, y, 0, 0}, STR_PWR_OFF_DELAYS, 0, 4,
          [=]() -> int32_t { return pwrDelayFromYaml(g_eeGeneral.pwrOffSpeed); },
          [=](int32_t newValue) {
            g_eeGeneral.pwrOffSpeed = pwrDelayToYaml(newValue);
            SET_DIRTY();
          });
    }
  },
#endif
#if defined(PWR_BUTTON_PRESS)
  // Pwr Off If Inactive
  {
    STR_DEF(STR_PWR_AUTO_OFF),
     [](Window* parent, coord_t x, coord_t y) {
       auto edit = new NumberEdit(parent,{x, y, EdgeTxStyles::EDIT_FLD_WIDTH_NARROW, EdgeTxStyles::UI_ELEMENT_HEIGHT}, 0,
           255, GET_SET_DEFAULT(g_eeGeneral.pwrOffIfInactive));
       edit->setSuffix(" min");
     }
  },
#endif
#if defined(HAPTIC)
  {
    // Power on/off haptic alarm
      STR_DEF(STR_PWR_ON_OFF_HAPTIC),
      [](Window* parent, coord_t x, coord_t y) {
        new ToggleSwitch(parent, {x, y, 0, 0}, GET_SET_INVERTED(g_eeGeneral.disablePwrOnOffHaptic));
      }
  },
#endif
#if defined(PXX2)
  {
    // Owner ID
    STR_DEF(STR_OWNER_ID),
    [](Window* parent, coord_t x, coord_t y) {
      new RadioTextEdit(parent, {x, y, 0, 0}, g_eeGeneral.ownerRegistrationID,
                        PXX2_LEN_REGISTRATION_ID);
    }
  },
#endif
  {
    // Country code
    STR_DEF(STR_COUNTRY_CODE),
    [](Window* parent, coord_t x, coord_t y) {
      new Choice(parent, {x, y, 0, 0}, STR_COUNTRY_CODES, 0, 2,
                GET_SET_DEFAULT(g_eeGeneral.countryCode));
    }
  },
  {
    // Audio language
    STR_DEF(STR_VOICE_LANGUAGE),
    [](Window* parent, coord_t x, coord_t y) {
      auto choice =
          new Choice(parent, {x, y, 0, 0}, 0, languagePackCount - 1,
                    GET_VALUE(currentLanguagePackIdx), [](uint8_t newValue) {
                      currentLanguagePackIdx = newValue;
                      currentLanguagePack = languagePacks[currentLanguagePackIdx];
                      strncpy(g_eeGeneral.ttsLanguage, currentLanguagePack->id, 2);
                      SET_DIRTY();
                    });
#if !defined(ALL_LANGS)
      choice->setTextHandler(
          [](uint8_t value) { return languagePacks[value]->name; });
#else
      choice->setTextHandler(
          [](uint8_t value) {
            // TODO: language name should always be in the language of the name, not
            //       the current UI language. Needs translation characters to be
            //       always available for all language names in the base font.
            //       temp solution - prepend language id to name.
            std::string s(languagePacks[value]->id);
            s += " - ";
            s += languagePacks[value]->name();
            return s;
          });
#endif
    }
  },
#if defined(ALL_LANGS)
  {
    // UI language
    STR_DEF(STR_TEXT_LANGUAGE),
    [](Window* parent, coord_t x, coord_t y) {
      auto choice =
          new Choice(parent, {x, y, 0, 0}, 0, languagePackCount - 1,
                    GET_VALUE(getLanguageId(g_eeGeneral.uiLanguage)),
                    [](uint8_t newValue) {
                      strncpy(g_eeGeneral.uiLanguage, languagePacks[newValue]->id, 2);
                      currentLangStrings = langStrings[newValue];
                      extern void setLanguageFont(int idx);
                      setLanguageFont(newValue);
                      PageGroup* pg = Window::pageGroup();
                      coord_t y = pg->getScrollY();
                      pg->onCancel();
                      QuickMenu::openPage(QM_RADIO_SETUP);
                      pg = Window::pageGroup();
                      pg->setScrollY(y);
                      // Force QM rebuild for language change
                      QuickMenu::shutdownQuickMenu();
                      SET_DIRTY();
                    });
      choice->setAvailableHandler([=](int n) { return isTextLangAvail(n); });
      choice->setTextHandler(
          [](uint8_t value) {
            // TODO: language name should always be in the language of the name, not
            //       the current UI language. Needs translation characters to be
            //       always available for all language names in the base font.
            //       temp solution - prepend language id to name.
            std::string s(languagePacks[value]->id);
            s += " - ";
            s += languagePacks[value]->name();
            return s;
          });
    }
  },
#endif
  {
    // Imperial units
    STR_DEF(STR_UNITS_SYSTEM),
    [](Window* parent, coord_t x, coord_t y) {
      new Choice(parent, {x, y, 0, 0}, STR_VUNITSSYSTEM, 0, 1,
                GET_SET_DEFAULT(g_eeGeneral.imperial));
    }
  },
  {
    // PPM units
    STR_DEF(STR_UNITS_PPM),
    [](Window* parent, coord_t x, coord_t y) {
      new Choice(parent, {x, y, 0, 0}, STR_PPMUNIT, PPM_PERCENT_PREC0, PPM_US,
                GET_SET_DEFAULT(g_eeGeneral.ppmunit));
    }
  },
  {
    // Switches delay
    STR_DEF(STR_SWITCHES_DELAY),
    [](Window* parent, coord_t x, coord_t y) {
      auto edit =
          new NumberEdit(parent, {x, y, EdgeTxStyles::EDIT_FLD_WIDTH_NARROW, 0}, 0, 100,
                        GET_SET_VALUE_WITH_OFFSET(g_eeGeneral.switchesDelay, 15));
      edit->setDisplayHandler([](int32_t value) {
        return formatNumberAsString(value * 10, 0, 0, nullptr, STR_MS);
      });
    }
  },
  {
    // USB mode
    STR_DEF(STR_USBMODE),
    [](Window* parent, coord_t x, coord_t y) {
      new Choice(parent, {x, y, RadioSetupPage::USB_MODE_W, 0}, STR_USBMODES,
                USB_UNSELECTED_MODE, USB_MAX_MODE,
                GET_SET_DEFAULT(g_eeGeneral.USBMode));
      if (g_model.usbMode != USBMODE_GLOBAL) {
        std::string s(STR_MODEL);
        s += " - ";
        s += STR_MODEL_USBMODES[g_model.usbMode];
        new StaticText(parent, {x + RadioSetupPage::USB_MODE_W + PAD_MEDIUM, y + PAD_SMALL + 1, 0, 0},
                       s.c_str(), COLOR_THEME_SECONDARY1_INDEX);
      }
    }
  },
#if defined(USB_CHARGE_CONTROL)
  {
    // Charge while radio on
    STR_DEF(STR_USB_CHARGE),
    [](Window* parent, coord_t x, coord_t y) {
      new ToggleSwitch(parent, {x, y, 0, 0},
                       GET_INVERTED(g_eeGeneral.usbChargeDisabled),
                       [](uint8_t newValue) {
                         g_eeGeneral.usbChargeDisabled = !newValue;
                         SET_DIRTY();
                         // take effect now, not only on the next plug
                         if (usbPlugged())
                           usbChargerEnableCharge(!g_eeGeneral.usbChargeDisabled);
                       });
    }
  },
#endif
#if defined(ROTARY_ENCODER_NAVIGATION) && !defined(USE_HATS_AS_KEYS)
  {
    STR_DEF(STR_ROTARY_ENC_MODE),
    [](Window* parent, coord_t x, coord_t y) {
      new Choice(parent, {x, y, 0, 0}, STR_ROTARY_ENC_OPT, ROTARY_ENCODER_MODE_NORMAL,
                ROTARY_ENCODER_MODE_INVERT_BOTH,
                GET_SET_DEFAULT(g_eeGeneral.rotEncMode));
    }
  },
#endif
#if defined(USE_HATS_AS_KEYS)
  {
    STR_DEF(STR_HATSMODE),
    [](Window* parent, coord_t x, coord_t y) {
      new Choice(parent, {x, y, RadioSetupPage::HATS_MODE_W, 0}, STR_HATSOPT, HATSMODE_TRIMS_ONLY,
                HATSMODE_SWITCHABLE, GET_SET_DEFAULT(g_eeGeneral.hatsMode));
      new TextButton(parent, {x + RadioSetupPage::HATS_MODE_W + PAD_MEDIUM, y, 0, 0}, "?", [=]() {
        new MessageDialog(STR_HATSMODE_KEYS, STR_HATSMODE_KEYS_HELP, "",
                          LEFT);
        return 0;
      });
    }
  },
#endif
  {
    // RX channel order
    STR_DEF(STR_DEF_CHAN_ORD),
    [](Window* parent, coord_t x, coord_t y) {
      uint8_t mains = adcGetMaxInputs(ADC_INPUT_MAIN);
      auto max_order = inputMappingGetMaxChannelOrder() - 1;
      auto choice = new Choice(parent, {x, y, 0, 0}, 0, max_order,
                          GET_SET_DEFAULT(g_eeGeneral.templateSetup));

      choice->setTextHandler([=](uint8_t value) {
        std::string s;
        for (uint8_t i = 0; i < mains; i++) {
          s += getAnalogShortLabel(inputMappingChannelOrder(value, i));
        }
        return s;
      });
    }
  },
  {
    // Stick mode
    STR_DEF(STR_MODE),
    [](Window* parent, coord_t x, coord_t y) {
      auto choice = new Choice(parent, {x, y, 0, 0}, 0, 3, GET_DEFAULT(g_eeGeneral.stickMode),
                          [=](uint8_t newValue) {
                            mixerTaskStop();
                            g_eeGeneral.stickMode = newValue;
                            SET_DIRTY();
                            // Throttle warning runs through the model-load state
                            // machine (pumped by perMain, flat stack — no nested
                            // LVGL run); its terminal restarts the mixer.
                            warningChecksStart(WCC_STICK_MODE);
                          });
      choice->setTextHandler([](uint8_t value) {
        auto stick0 = inputMappingConvertMode(value, 0);
        auto stick1 = inputMappingConvertMode(value, 1);
        return std::to_string(1 + value) + ": " + STR_LEFT_STICK + " = " +
              std::string(getMainControlLabel(stick0)) + "+" +
              std::string(getMainControlLabel(stick1));
      });
    }
  },
  {nullptr, nullptr},
};

RadioSetupPage::RadioSetupPage(const PageDef& pageDef) : PageGroupItem(pageDef, PAD_TINY) {}

static bool hasShortcutKeys()
{
#if defined(USE_HATS_AS_KEYS)
  return true;
#else
  return keysGetSupported() & ((1 << KEY_MODEL) | (1 << KEY_SYS) | (1 << KEY_TELE));
#endif
}

#if defined(USB_COMPANION)
// s71 (owner D-BAY-5/6, 2026-11-11): the colour radios' ULTRAEDGE screen, SYS › Radio settings › UltraEdge. The same
// Connect: choice, saved default and status line as the B&W companion screen (gui/128x64/ui_companion_stubs.cpp), in this
// UI's style: the Connect list holds only the choices this radio has (BLE AUX once AUX1 is UltraEdge in SYS › Hardware;
// BLE bay in a bay build). "Save as default" keeps it. Decisions: ue_connect_ui.h.
// s73 (radio day F-1, owner 2026-11-15 "pick, then apply after a pause"): a pick from the Connect list only moves the
// choice: it shows as "[USB SD card]" with "Applies in 2 s, RTN cancels" on the Status line and applies 2 s after the
// last pick, until power-off. RTN (or the header back arrow) while it is pending keeps the mode in use and stays on the
// page; the next RTN leaves. The pause holds while the list (or any window) is open on top; leaving the page cancels.
#include "static.h"
#include "thirdparty/ultraedge/ue_connect_ui.h"
#include "thirdparty/ultraedge/ue_version.h"
#include "stamp.h"
#if defined(ALL_LANGS) && !defined(BOOT)
static const char* ueStrUltraEdge() { return "UltraEdge"; }
#define UE_STR_PAGE ueStrUltraEdge
#else
#define UE_STR_PAGE "UltraEdge"
#endif
static const char* s_ueConnMsg = nullptr;   // "Saved" / "SD card: not saved", shown for 3 s on the status line
static uint32_t s_ueConnMsgAt = 0;
// s73: the Connect choice brackets a pending pick; the label is redrawn when the pick applies or is cancelled.
class UeConnChoice : public Choice
{
 public:
  using Choice::Choice;
 protected:
  bool lastPending = false;
  std::string getLabelText() override
  {
    std::string s = Choice::getLabelText();
    return ueconn::isPending() ? "[" + s + "]" : s;
  }
  void checkEvents() override
  {
    if (ueconn::isPending() != lastPending) { lastPending = ueconn::isPending(); currentValue = INT_MAX; }
    Choice::checkEvents();
  }
};
// s73: the page runs the pause (applies after it, holds it while a window is on top) and RTN cancels a pending pick.
// R-BL-BONDSAFE (owner 2026-11-26): two lines under Status, "Phones: [Pair a phone]" and "[Forget phones]", shown only
// while a BLE route (bay or AUX) is in use and the module hears the radio (ueconn::pairOffered); the lines below them
// move up while they are hidden (one button per line: it fits the narrow portrait column too). "Forget phones" asks first (a dialog). The Status line then counts the 2 minutes down.
class UeConnectPage : public SubPage
{
 public:
  std::vector<Window*> phones;  // the two button lines
  std::vector<Window*> below;   // the lines under them, moved up while they are hidden
  bool phonesShown = true;
  bool askForget = false;
  void showPhones(bool v)
  {
    if (phones.empty() || v == phonesShown) return;
    phonesShown = v;
    coord_t h = 0;
    for (auto w : phones) { w->show(v); h += w->height(); }
    for (auto w : below) w->setTop(w->top() + (v ? h : -h));
  }
  UeConnectPage() : SubPage(ICON_RADIO_SETUP, STR_MAIN_RADIO_SETTINGS, "ULTRAEDGE") { ueconn::cancelPending(); }
  void onCancel() override
  {
    if (Window::topWindow() == this && ueconn::cancelPending()) return;   // RTN / back arrow: keep the mode in use
    ueconn::cancelPending();   // quick menu, shortcut keys: the page closes, the pick never applies
    SubPage::onCancel();
  }
  // UltraEdge 3.x port: main has no virtual Window::deleteLater() (2.12 hook); the destructor covers every close path.
  ~UeConnectPage() override { ueconn::cancelPending(); }
  void checkEvents() override
  {
    SubPage::checkEvents();
    if (Window::topWindow() != this) ueconn::holdPending();   // the list is open: still picking
    else ueconn::pendingTick();
    askIfDue();
    showPhones(ueconn::pairOffered());
    forgetIfAsked();
  }
  // R-BL-BONDSAFE: "Forget phones" pressed: ask here, once (the dialog runs its own loop; the guard as in askIfDue).
  void forgetIfAsked()
  {
    static bool asking = false;
    if (!askForget || asking) return;
    asking = true;
    askForget = false;
    if (confirmationDialog("Forget phones?",
                           "The Baylink module forgets every phone it knows and restarts. Pair a phone again within "
                           "2 minutes.", false) && ueconn::pairOffered())
      ueconn::pairForget();
    asking = false;
  }
  // R-BAY-EXT-RF-OFF: BLE bay chosen while this model's External RF has the bay (or leaving it with a kept setup): ask
  // here, once; the dialog runs its own loop, so a guard keeps checkEvents from asking again inside it.
  void askIfDue()
  {
    static bool asking = false;
    const uint8_t a = ueconn::askKind();
    if (!a || asking) return;
    asking = true;
    bool yes = a == uebay::RF_ASK_OFF
      ? confirmationDialog("External RF uses the bay",
                           "This model's External RF (ELRS) uses the module bay. Set it to None so the Baylink can "
                           "connect? Its setup is kept and offered back when you leave BLE bay.", false)
      : confirmationDialog("Put External RF back?",
                           "This model's External RF was set to None for the Bluetooth link. Put its setup back now?",
                           false);
    ueconn::answer(yes);
    asking = false;
  }
};
static void ueConnectPage()
{
  auto page = new UeConnectPage();
  page->setupLine("Connect", [](Window* parent, coord_t x, coord_t y) {
    auto c = new UeConnChoice(parent, {x, y, 0, 0}, ueconn::NAME, 0, uebay::C_N - 1,
                        []() { return (int)ueconn::shown(); },
                        [](int v) { s_ueConnMsg = nullptr; ueconn::pick((uint8_t)v); });
    c->setAvailableHandler([](int v) { return ueconn::available((uint8_t)v); });
  });
  page->setupLine("Default", [](Window* parent, coord_t x, coord_t y) {
    new DynamicText(parent, {x, y + PAD_MEDIUM, 0, 0}, []() { return std::string(ueconn::NAME[ueconn::saved()]); });
  });
  page->setupLine("", [](Window* parent, coord_t x, coord_t y) {
    new TextButton(parent, {x, y, 0, 0}, "Save as default", []() -> uint8_t {
      s_ueConnMsg = ueconn::saveDefault();
      s_ueConnMsgAt = g_tmr10ms;
      return 0;
    });
  });
  page->setupLine("Status", [](Window* parent, coord_t x, coord_t y) {
    new DynamicText(parent, {x, y + PAD_MEDIUM, 0, 0}, []() {
      if (const char* p = ueconn::pendingStatus("RTN")) return std::string(p);   // s73
      if (s_ueConnMsg && (uint32_t)(g_tmr10ms - s_ueConnMsgAt) < 300) return std::string(s_ueConnMsg);
      s_ueConnMsg = nullptr;
      if (const char* n = ueconn::noteNow()) return std::string(n);   // R-BAY-EXT-RF-OFF
      if (const char* a = ueconn::pairStatus(false)) return std::string(a);   // R-BL-BONDSAFE: the 2 minutes
      return std::string(ueconn::status(ueconn::now()));
    });
  });
  page->phones.push_back(page->setupLine("Phones", [](Window* parent, coord_t x, coord_t y) {
    new TextButton(parent, {x, y, 0, 0}, "Pair a phone", []() -> uint8_t {
      s_ueConnMsg = nullptr;
      if (ueconn::pairOffered()) ueconn::pairOpen();
      return 0;
    });
  }));
  page->phones.push_back(page->setupLine("", [page](Window* parent, coord_t x, coord_t y) {
    new TextButton(parent, {x, y, 0, 0}, "Forget phones", [page]() -> uint8_t {
      s_ueConnMsg = nullptr;
      page->askForget = true;
      return 0;
    });
  }));
  page->below.push_back(page->setupLine("Settings", [](Window* parent, coord_t x, coord_t y) {
    new StaticText(parent, {x, y + PAD_MEDIUM, 0, 0}, "are in the UltraEdge app");
  }));
  // Identity (s28, s38): the same FW/VERS/GIT#/DATE the Version page and the app show.
  page->below.push_back(page->setupLine("Firmware", [](Window* parent, coord_t x, coord_t y) {
    new StaticText(parent, {x, y + PAD_MEDIUM, 0, 0}, "UE " UE_FW_VERSION "  git " UE_GIT);
  }));
  page->below.push_back(page->setupLine("Built", [](Window* parent, coord_t x, coord_t y) {
    new StaticText(parent, {x, y + PAD_MEDIUM, 0, 0}, UE_BUILD_DATE " " UE_BUILD_TIME "  EdgeTX " GIT_STR);
  }));
  page->showPhones(ueconn::pairOffered());
}
#endif

const static PageButtonDef radioSetupButtons[] = {
#if defined(USB_COMPANION)
  {UE_STR_PAGE, []() { ueConnectPage(); }},   // s71: first, where the pilot looks for it
#endif
#if defined(AUDIO)
  {STR_DEF(STR_SOUND_LABEL), []() { new SubPage(ICON_RADIO_SETUP, STR_MAIN_RADIO_SETTINGS, STR_SOUND_LABEL, soundPageSetupLines); }},
#endif
#if defined(VARIO)
  {STR_DEF(STR_VARIO), []() { new SubPage(ICON_RADIO_SETUP, STR_MAIN_RADIO_SETTINGS, STR_VARIO, varioPageSetupLines); }},
#endif
#if defined(HAPTIC)
  {STR_DEF(STR_HAPTIC_LABEL), []() { new SubPage(ICON_RADIO_SETUP, STR_MAIN_RADIO_SETTINGS, STR_HAPTIC_LABEL, hapticPageSetupLines); }},
#endif
  {STR_DEF(STR_ALARMS_LABEL), []() { new SubPage(ICON_RADIO_SETUP, STR_MAIN_RADIO_SETTINGS, STR_ALARMS_LABEL, alarmsPageSetupLines); }},
  {STR_DEF(STR_BACKLIGHT_LABEL), []() { (new SubPage(ICON_RADIO_SETUP, STR_MAIN_RADIO_SETTINGS, STR_BACKLIGHT_LABEL, backlightSetupLines))->useFlexLayout(); }},
#if defined(STATUS_LED_COLORS)
  {STR_DEF(STR_STATUS_LED), []() { new SubPage(ICON_RADIO_SETUP, STR_MAIN_RADIO_SETTINGS, STR_STATUS_LED, statusLedSetupLines); }},
#endif
  {STR_DEF(STR_GPS), []() { new SubPage(ICON_RADIO_SETUP, STR_MAIN_RADIO_SETTINGS, STR_GPS, gpsPageSetupLines); }},
  {STR_DEF(STR_ENABLED_FEATURES), []() { new SubPage(ICON_RADIO_SETUP, STR_MAIN_RADIO_SETTINGS, STR_ENABLED_FEATURES, viewOptionsPageSetupLines); }},
  {STR_DEF(STR_MAIN_MENU_MANAGE_MODELS), []() { new SubPage(ICON_RADIO_SETUP, STR_MAIN_RADIO_SETTINGS, STR_MAIN_MENU_MANAGE_MODELS, manageModelsSetupLines); }},
  {STR_DEF(STR_KEY_SHORTCUTS), []() { new QMKeyShortcutsPage(); }, nullptr, []() { return hasShortcutKeys(); }},
  {STR_DEF(STR_QUICK_MENU_FAVORITES), []() { new QMFavoritesPage(); }, nullptr},
  {nullptr},
};

// Radio specific setup lines, added after the common ones
__attribute__((weak)) void customRadioSetupLines(Window* window, PaddingSize padding) {}

void RadioSetupPage::build(Window* window)
{
  window->setFlexLayout(LV_FLEX_FLOW_COLUMN, padding);
  window->padBottom(PAD_LARGE);

  // Date & time picker including labels
  new DateTimeWindow(window, {0, 0, LCD_W - padding * 2, EdgeTxStyles::UI_ELEMENT_HEIGHT * 2 + PAD_TINY * 2 + PAD_MEDIUM});

  // Sub-pages
  new SetupButtonGroup(window, {0, 0, LCD_W - padding * 2, 0}, BTN_COLS, radioSetupButtons, BTN_H);

  SetupLine::showLines(window, 0, SubPage::EDT_X, padding, setupLines);
  customRadioSetupLines(window, padding);
}
