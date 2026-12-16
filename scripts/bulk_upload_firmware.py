import os
from bulk_upload_icons import upload_to_pure_data

def main():
    fw_path = os.path.join("firmware", "iwlsohr.uco")
    if os.path.exists(fw_path):
        print(f"Uploading Wi-Fi firmware {fw_path} -> /IWLSOHR.UCO...")
        upload_to_pure_data(fw_path, "IWLSOHR.UCO")
    else:
        print("Warning: firmware/iwlsohr.uco not found, skipping firmware upload")

if __name__ == "__main__":
    main()
